/* Loading, saving and watching real files, without a window.
 * Run with: meson test -C build */
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "document.h"

static char *dir;

static char *
path_of(const char *name)
{
    return g_build_filename(dir, name, NULL);
}

static void
write_file(const char *path, const char *data, gssize len)
{
    /* In place, unlike g_file_set_contents() */
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    g_assert_cmpint(fd, >=, 0);
    if (len < 0) len = (gssize)strlen(data);
    g_assert_cmpint(write(fd, data, (size_t)len), ==, len);
    close(fd);
}

static void
assert_file(const char *path, const char *data, gssize len)
{
    char *got;
    gsize got_len;
    g_assert_true(g_file_get_contents(path, &got, &got_len, NULL));
    if (len < 0) len = (gssize)strlen(data);
    g_assert_cmpmem(got, got_len, data, len);
    g_free(got);
}

static void
assert_no_leftovers(void)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    const char *name;
    while ((name = g_dir_read_name(d))) g_assert_false(g_str_has_prefix(name, ".vite_save_"));
    g_dir_close(d);
}

static void
on_loaded(GObject *source, GAsyncResult *res, gpointer user_data)
{
    int *result = user_data;
    *result = document_load_file_finish((Document *)source, res, NULL) ? 1 : 0;
}

static Document *
load(const char *path)
{
    Document *doc = document_new_empty();
    int result = -1;
    document_load_file_async(doc, path, NULL, on_loaded, &result);
    while (result < 0) g_main_context_iteration(NULL, TRUE);
    g_assert_cmpint(result, ==, 1);
    return doc;
}

static GError *
finish(DocumentSaveTask *task)
{
    GError *error = NULL;
    while (!document_save_async_step(task, 10000, NULL));
    document_save_async_finish(task, &error);
    return error;
}

static void
save(Document *doc, const char *path)
{
    GError *error = NULL;
    DocumentSaveTask *task = document_save_async_start(doc, path, &error);
    g_assert_no_error(error);
    error = finish(task);
    g_assert_no_error(error);
    g_assert_false(document_is_modified(doc));
}

static void
run_for(guint ms)
{
    gint64 end = g_get_monotonic_time() + ms * 1000;
    while (g_get_monotonic_time() < end) {
        while (g_main_context_iteration(NULL, FALSE));
        g_usleep(5000);
    }
}

static void
count_change(Document *doc G_GNUC_UNUSED, void *user_data)
{
    (*(int *)user_data)++;
}

static void
test_save_twice(void)
{
    char *path = path_of("twice");
    int changes = 0;
    write_file(path, "one\n", -1);
    g_assert_cmpint(g_chmod(path, 0640), ==, 0);
    Document *doc = load(path);
    document_add_external_change_callback(doc, count_change, &changes);
    for (int i = 0; i < 3; i++) {
        document_insert(doc, 0, "x", 1);
        g_assert_cmpint(document_check_save_conflict(doc, path), ==, DOCUMENT_SAVE_SAFE);
        save(doc, path);
        run_for(300);
    }
    assert_file(path, "xxxone\n", -1);
    g_assert_cmpint(changes, ==, 0); /* our own saves are not outside changes */
    GStatBuf st;
    g_stat(path, &st);
    g_assert_cmpint(st.st_mode & 0777, ==, 0640);
    document_free(doc);
    g_free(path);
}

/* A change of the same size, right after our own save */
static void
test_quick_change(void)
{
    char *path = path_of("quick");
    int changes = 0;
    write_file(path, "one\n", -1);
    Document *doc = load(path);
    document_add_external_change_callback(doc, count_change, &changes);
    document_insert(doc, 0, "x", 1);
    save(doc, path);
    g_usleep(20000);
    write_file(path, "yone\n", -1);
    g_assert_cmpint(document_check_save_conflict(doc, path), ==, DOCUMENT_SAVE_CHANGED_ON_DISK);
    run_for(700);
    g_assert_cmpint(changes, ==, 1);
    /* Having been told does not make it safe */
    g_assert_cmpint(document_check_save_conflict(doc, path), ==, DOCUMENT_SAVE_CHANGED_ON_DISK);
    char *other = path_of("quick-copy");
    g_assert_cmpint(document_check_save_conflict(doc, other), ==, DOCUMENT_SAVE_SAFE);
    document_free(doc);
    g_free(other);
    g_free(path);
}

/* Another program writes into the open file. Small files: our text stays whole.
 * Big ones: it may change, but reading it must not crash. */
static void
check_overwritten_in_place(int lines, int width, gboolean stays)
{
    GString *s = g_string_new(NULL);
    for (int i = 0; i < lines; i++) g_string_append_printf(s, "line %d %0*d\n", i, width, 0);
    char *path = path_of("in-place"), *copy = path_of("in-place-copy");
    write_file(path, s->str, (gssize)s->len);
    Document *doc = load(path);
    g_assert_true(document_shares_file(doc) == !stays);
    write_file(path, "theirs\n", -1);
    document_insert(doc, 0, "mine ", 5);

    size_t count = document_get_line_count(doc);
    for (size_t i = 0; i < count; i += stays ? 1 : count / 40) {
        size_t len;
        g_free(document_get_line(doc, i, &len));
        g_free(document_get_line_truncated(doc, i, &len, 100, NULL));
        document_get_line_length(doc, i);
        document_get_line_of_offset(doc, document_get_offset_of_line(doc, i));
    }
    if (stays) {
        save(doc, copy);
        g_string_prepend(s, "mine ");
        assert_file(copy, s->str, (gssize)s->len);
    }
    document_free(doc);
    g_unlink(path);
    g_string_free(s, TRUE);
    g_free(copy);
    g_free(path);
}

static void
test_overwritten_in_place(void)
{
    check_overwritten_in_place(300, 10, TRUE);
    check_overwritten_in_place(20000, 10, TRUE);
    check_overwritten_in_place(40000, 1000, FALSE);
}

/* Copies of all open files together stay within 128 MB, and closing a file makes room */
static void
test_copy_limit(void)
{
    char *path = path_of("limit");
    Document *docs[5];
    write_file(path, "", 0);
    g_assert_cmpint(truncate(path, 30 * 1024 * 1024), ==, 0);
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < 5; i++) {
            docs[i] = load(path);
            g_assert_true(document_shares_file(docs[i]) == (i == 4));
        }
        document_free(docs[0]);
        docs[0] = load(path);
        g_assert_false(document_shares_file(docs[0]));
        for (int i = 0; i < 5; i++) document_free(docs[i]);
    }
    g_unlink(path);
    g_free(path);
}

static void
test_atomic_replace_and_touch(void)
{
    char *path = path_of("atomic"), *temp = path_of("atomic.new");
    int changes = 0;
    write_file(path, "one\n", -1);
    Document *doc = load(path);
    document_add_external_change_callback(doc, count_change, &changes);
    g_assert_cmpint(g_chmod(path, 0600), ==, 0); /* not a change of the text */
    run_for(400);
    g_assert_cmpint(changes, ==, 0);
    write_file(temp, "two\n", -1);
    g_assert_cmpint(g_rename(temp, path), ==, 0);
    run_for(700);
    g_assert_cmpint(changes, ==, 1);
    document_free(doc);
    g_free(temp);
    g_free(path);
}

static void
test_change_during_load(void)
{
    char *path = path_of("load");
    write_file(path, "one\n", -1);
    Document *doc = document_new_empty();
    int result = -1, changes = 0;
    document_add_external_change_callback(doc, count_change, &changes);
    document_load_file_async(doc, path, NULL, on_loaded, &result);
    g_usleep(20000);
    write_file(path, "one two\n", -1);
    while (result < 0) g_main_context_iteration(NULL, TRUE);
    g_assert_cmpint(document_check_save_conflict(doc, path), ==, DOCUMENT_SAVE_CHANGED_ON_DISK);
    run_for(1000);
    g_assert_cmpint(changes, ==, 1);
    document_free(doc);
    g_free(path);
}

static void
test_change_during_save(void)
{
    char *path = path_of("during"), *temp = path_of("during.new");
    write_file(path, "one\n", -1);
    Document *doc = load(path);
    document_insert(doc, 0, "mine ", 5);
    DocumentSaveTask *task = document_save_async_start(doc, path, NULL);
    write_file(temp, "theirs\n", -1);
    g_assert_cmpint(g_rename(temp, path), ==, 0);
    GError *error = finish(task);
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    assert_file(path, "theirs\n", -1);
    assert_no_leftovers();
    g_assert_true(document_is_modified(doc));
    /* Saving again replaces it: the caller has asked by then */
    save(doc, path);
    assert_file(path, "mine one\n", -1);
    document_free(doc);
    g_free(temp);
    g_free(path);
}

/* The file changes while the user is still being asked */
static void
test_change_during_question(void)
{
    char *path = path_of("question");
    write_file(path, "one\n", -1);
    Document *doc = load(path);
    document_insert(doc, 0, "mine ", 5);
    write_file(path, "second\n", -1);
    g_assert_cmpint(document_check_save_conflict(doc, path), ==, DOCUMENT_SAVE_CHANGED_ON_DISK);
    write_file(path, "third version\n", -1);
    GError *error = NULL;
    g_assert_null(document_save_async_start(doc, path, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
    g_clear_error(&error);
    assert_file(path, "third version\n", -1);
    g_assert_cmpint(document_check_save_conflict(doc, path), ==, DOCUMENT_SAVE_CHANGED_ON_DISK);
    save(doc, path);
    assert_file(path, "mine one\n", -1);
    document_free(doc);
    g_free(path);
}

static void
test_moved_in(void)
{
    char *path = path_of("moved"), *sub = path_of("sub"), *other = g_build_filename(sub, "moved", NULL);
    int changes = 0;
    write_file(path, "one\n", -1);
    g_assert_cmpint(g_mkdir(sub, 0700), ==, 0);
    write_file(other, "from elsewhere\n", -1);
    Document *doc = load(path);
    document_add_external_change_callback(doc, count_change, &changes);
    run_for(400);
    g_assert_cmpint(g_rename(other, path), ==, 0);
    run_for(1000);
    g_assert_cmpint(changes, ==, 1);
    g_rmdir(sub);
    document_free(doc);
    g_free(other);
    g_free(sub);
    g_free(path);
}

/* Truncated, and written only a while later: told once, when it is complete */
static void
test_slow_writer(void)
{
    char *path = path_of("slow");
    int changes = 0;
    write_file(path, "one\n", -1);
    Document *doc = load(path);
    document_add_external_change_callback(doc, count_change, &changes);
    run_for(400);
    write_file(path, "", 0);
    run_for(600);
    g_assert_cmpint(changes, ==, 0);
    write_file(path, "one and two\n", -1);
    run_for(1000);
    g_assert_cmpint(changes, ==, 1);
    write_file(path, "", 0); /* really empty now */
    run_for(2800);
    g_assert_cmpint(changes, ==, 2);
    document_free(doc);
    g_free(path);
}

static void
test_created_meanwhile(void)
{
    char *path = path_of("new");
    Document *doc = document_new_empty();
    document_set_file_path(doc, path);
    document_insert(doc, 0, "mine\n", 5);
    g_assert_cmpint(document_check_save_conflict(doc, path), ==, DOCUMENT_SAVE_SAFE);
    write_file(path, "theirs\n", -1);
    g_assert_cmpint(document_check_save_conflict(doc, path), ==, DOCUMENT_SAVE_CHANGED_ON_DISK);
    document_free(doc);
    g_free(path);
}

static void
test_deleted_meanwhile(void)
{
    char *path = path_of("deleted");
    write_file(path, "one\n", -1);
    Document *doc = load(path);
    g_assert_cmpint(g_unlink(path), ==, 0);
    g_assert_cmpint(document_check_save_conflict(doc, path), ==, DOCUMENT_SAVE_SAFE);
    save(doc, path);
    assert_file(path, "one\n", -1);
    document_free(doc);
    g_free(path);
}

static void
test_write_protected(void)
{
    if (geteuid() == 0) {
        g_test_skip("root may write to every file");
        return;
    }
    char *path = path_of("protected");
    write_file(path, "one\n", -1);
    g_assert_cmpint(g_chmod(path, 0444), ==, 0);
    Document *doc = load(path);
    g_assert_true(document_is_read_only(doc));
    document_insert(doc, 0, "x", 1);
    GError *error = NULL;
    g_assert_null(document_save_async_start(doc, path, &error));
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    g_clear_error(&error);
    assert_file(path, "one\n", -1);
    assert_no_leftovers();
    document_free(doc);
    g_free(path);
}

static void
test_links(void)
{
    char *path = path_of("target"), *link_path = path_of("link"), *name = path_of("second-name");
    int changes = 0;
    write_file(path, "one\n", -1);
    g_assert_cmpint(symlink("target", link_path), ==, 0);
    Document *doc = load(link_path);
    document_add_external_change_callback(doc, count_change, &changes);
    document_insert(doc, 0, "x", 1);
    save(doc, link_path);
    g_assert_true(g_file_test(link_path, G_FILE_TEST_IS_SYMLINK));
    assert_file(path, "xone\n", -1);
    write_file(path, "changed\n", -1); /* through the target, not the link */
    run_for(700);
    g_assert_cmpint(changes, ==, 1);
    document_free(doc);

    g_assert_cmpint(link(path, name), ==, 0);
    doc = load(path);
    g_assert_cmpint(document_check_save_conflict(doc, path), ==, DOCUMENT_SAVE_HARD_LINKED);
    save(doc, path);
    g_assert_cmpint(document_check_save_conflict(doc, path), ==, DOCUMENT_SAVE_SAFE);
    document_free(doc);
    g_free(name);
    g_free(link_path);
    g_free(path);
}

static void
check_roundtrip(const char *data, gssize len, NewlineType convert, const char *converted, gssize converted_len)
{
    char *path = path_of("endings");
    write_file(path, data, len);
    Document *doc = load(path);
    save(doc, path);
    assert_file(path, data, len);
    document_convert_newlines(doc, convert);
    save(doc, path);
    assert_file(path, converted, converted_len);
    document_free(doc);
    g_free(path);
}

static void
test_line_endings(void)
{
    check_roundtrip("a\nb\n", -1, NEWLINE_CRLF, "a\r\nb\r\n", -1);
    check_roundtrip("a\r\nb\r\n", -1, NEWLINE_LF, "a\nb\n", -1);
    check_roundtrip("a\rb\r", -1, NEWLINE_LF, "a\nb\n", -1);
    /* Mixed: every line keeps its own until the user picks one */
    check_roundtrip("a\r\nb\nc\rd", -1, NEWLINE_LF, "a\nb\nc\nd", -1);
    check_roundtrip("a\nb\r\n", -1, NEWLINE_CRLF, "a\r\nb\r\n", -1);
    check_roundtrip("\0\n\1\r\2\r\n", 7, NEWLINE_LF, "\0\n\1\n\2\n", 6);
    check_roundtrip("\377\376a\0\r\0\n\0b\0\n\0", 12, NEWLINE_LF, "\377\376a\0\n\0b\0\n\0", 10);
}

static void
test_big_mixed(void)
{
    /* The odd line is far away from the first one, in another chunk */
    GString *s = g_string_new(NULL);
    for (int i = 0; i < 50000; i++) g_string_append_printf(s, "line %d\n", i);
    g_string_append(s, "odd\r\nlast \303\251");
    char *path = path_of("big");
    write_file(path, s->str, (gssize)s->len);
    Document *doc = load(path);
    document_insert(doc, 0, "\n", 1);
    save(doc, path);
    g_string_prepend(s, "\n");
    assert_file(path, s->str, (gssize)s->len);
    document_free(doc);
    g_string_free(s, TRUE);
    g_free(path);
}

int
main(int argc, char **argv)
{
    dir = g_dir_make_tmp("vite-test-XXXXXX", NULL);
    g_assert_nonnull(dir);
    char *cache = path_of("cache");
    g_setenv("XDG_CACHE_HOME", cache, TRUE); /* stay out of the cache of a running ViTE */
    g_free(cache);

    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/save/twice", test_save_twice);
    g_test_add_func("/save/change-during-save", test_change_during_save);
    g_test_add_func("/save/change-during-question", test_change_during_question);
    g_test_add_func("/watch/moved-in", test_moved_in);
    g_test_add_func("/watch/slow-writer", test_slow_writer);
    g_test_add_func("/save/created-meanwhile", test_created_meanwhile);
    g_test_add_func("/save/deleted-meanwhile", test_deleted_meanwhile);
    g_test_add_func("/save/write-protected", test_write_protected);
    g_test_add_func("/save/links", test_links);
    g_test_add_func("/save/line-endings", test_line_endings);
    g_test_add_func("/save/big-mixed", test_big_mixed);
    g_test_add_func("/watch/quick-change", test_quick_change);
    g_test_add_func("/watch/overwritten-in-place", test_overwritten_in_place);
    g_test_add_func("/load/copy-limit", test_copy_limit);
    g_test_add_func("/watch/atomic-replace", test_atomic_replace_and_touch);
    g_test_add_func("/watch/change-during-load", test_change_during_load);
    int status = g_test_run();

    if (status == 0) {
        GFile *file = g_file_new_for_path(dir);
        GFileEnumerator *e = g_file_enumerate_children(file, "standard::name", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
        GFileInfo *info;
        while (e && (info = g_file_enumerator_next_file(e, NULL, NULL))) {
            char *path = path_of(g_file_info_get_name(info));
            if (g_unlink(path) != 0) { /* cache/vite */
                char *sub = g_build_filename(path, "vite", NULL);
                g_rmdir(sub);
                g_rmdir(path);
                g_free(sub);
            }
            g_free(path);
            g_object_unref(info);
        }
        g_clear_object(&e);
        g_object_unref(file);
        g_rmdir(dir);
    }
    g_free(dir);
    return status;
}
