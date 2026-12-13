// yabgu_gui.c
// https://github.com/kyzenia
//
// Yabgu's window, made with GTK 4. The cipher itself is in yabgu_core.c; this
// file only puts a face on it:
//   - choose a file (or drop it on the window)
//   - seed and key fields that hide what you type (the eye button shows it)
//   - Encrypt and Decrypt, which run on a worker thread, with a progress bar
//     and a Cancel button
// Like the command-line Yabgu, the new file goes next to the original
// (encrypting adds ".yabgu", decrypting takes it off), and the original is
// deleted once the new file is safely on the disk.
//
// Safety choices:
//   - Nothing goes over the network.
//   - The seed and key fields keep their text in memory that GTK wipes, and
//     it can't be copied out of them while it's hidden. A seed or key copied
//     once shown is cleared from the clipboard after 30 seconds (and when
//     Yabgu closes), and marked so that clipboard history tools that honor
//     the mark skip it.
//   - No emoji picker (it saves the emoji you pick) and no undo history.
//   - Every copy of the seed and key that Yabgu itself makes is wiped before
//     it's freed.
//   - Error messages never depend on whether the seed or key is right.

#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

#include "yabgu_core.h"

#define APP_ID "io.github.kyzenia.Yabgu"
#define CLEAR_SECONDS 30

#define SEED_HELP "The seed must be a whole number of up to 4,000 digits, with an optional minus sign."
#define KEY_HELP "The key must be numbers with single dots between them, like 987.1.242 " \
                 "(up to 256 numbers of up to 18 digits)."

// One Encrypt or Decrypt, handed to the worker thread.
typedef struct {
    char *in, *out;                 // file paths (UTF-8 on Windows)
    char *seed, *key;               // copies, wiped by jobFree()
    int decrypt;
    YabguResult result;
    int error, deleteError;
    gint stage, permille, cancel;   // shared with the worker thread
} Job;

typedef struct {
    GtkWidget *window;
    GtkWidget *drop, *icon, *fileName, *fileInfo, *choose;
    GtkWidget *seed, *key, *encrypt, *decrypt;
    GtkWidget *progressRow, *progress, *cancel;
    GtkWidget *status;
    char *path;                     // the chosen file, or NULL
    Job *running;                   // the job on the worker thread, or NULL
    guint progressTimer;
    gboolean closeWhenDone;
    GtkCssProvider *colors;         // the light or dark set of colors
    GdkContentProvider *copied;     // a seed or key Yabgu put on the clipboard, or NULL
    guint clearTimer;
} Yabgu;

static void wipeFree(char *s) {
    if (!s) return;
    yabgu_wipe(s, strlen(s));
    g_free(s);
}

/* ---------- small helpers ---------- */

typedef enum { NOTE, GOOD, BAD } Tone;

static void status(Yabgu *y, Tone tone, const char *format, ...) G_GNUC_PRINTF(3, 4);
static void status(Yabgu *y, Tone tone, const char *format, ...) {
    va_list args;
    va_start(args, format);
    char *message = g_strdup_vprintf(format, args);
    va_end(args);
    gtk_label_set_text(GTK_LABEL(y->status), message);
    g_free(message);
    gtk_widget_remove_css_class(y->status, "error");
    gtk_widget_remove_css_class(y->status, "success");
    gtk_widget_remove_css_class(y->status, "dim-label");
    gtk_widget_add_css_class(y->status, tone == BAD ? "error" : tone == GOOD ? "success" : "dim-label");
}

// A file's name as people read it (file names on Linux are bytes, not text).
static char *shownName(const char *path) {
    return g_filename_display_basename(path);
}

static gboolean isYabguFile(const char *path) {
    return g_str_has_suffix(path, YABGU_SUFFIX) && strlen(path) > strlen(YABGU_SUFFIX);
}

// The button that fits the chosen file gets the color: Decrypt for a
// ".yabgu" file, else Encrypt.
static void suggest(Yabgu *y) {
    gboolean dec = y->path && isYabguFile(y->path);
    GtkWidget *main = dec ? y->decrypt : y->encrypt, *other = dec ? y->encrypt : y->decrypt;
    gtk_widget_remove_css_class(main, "tonal");
    gtk_widget_add_css_class(main, "suggested-action");
    gtk_widget_remove_css_class(other, "suggested-action");
    gtk_widget_add_css_class(other, "tonal");
}

// Shows a file in the drop area: its name, size and folder.
static void setFile(Yabgu *y, const char *path) {
    g_free(y->path);
    y->path = path ? g_strdup(path) : NULL;
    if (!path) {
        gtk_image_set_from_icon_name(GTK_IMAGE(y->icon), "document-open-symbolic");
        gtk_widget_add_css_class(y->icon, "dim-label");
        gtk_label_set_text(GTK_LABEL(y->fileName), "Drop a file here");
        gtk_label_set_text(GTK_LABEL(y->fileInfo), "or choose one");
        gtk_button_set_label(GTK_BUTTON(y->choose), "_Choose File…");
    } else {
        char *name = shownName(path);
        char *dir = g_path_get_dirname(path);
        char *shownDir = g_filename_display_name(dir);
        GStatBuf st;
        char *size = (g_stat(path, &st) == 0) ? g_format_size((guint64)st.st_size) : g_strdup("?");
        char *info = g_strdup_printf("%s, in %s", size, shownDir);
        // A ".yabgu" file gets Yabgu's own icon (built in, so it's there on Windows too).
        gboolean ours = isYabguFile(path);
        gtk_image_set_from_icon_name(GTK_IMAGE(y->icon), ours ? APP_ID : "text-x-generic-symbolic");
        if (ours) gtk_widget_remove_css_class(y->icon, "dim-label");
        else gtk_widget_add_css_class(y->icon, "dim-label");
        gtk_label_set_text(GTK_LABEL(y->fileName), name);
        gtk_label_set_text(GTK_LABEL(y->fileInfo), info);
        gtk_button_set_label(GTK_BUTTON(y->choose), "_Choose Another File…");
        g_free(info);
        g_free(size);
        g_free(shownDir);
        g_free(dir);
        g_free(name);
    }
    suggest(y);
}

// Takes a file the user picked or dropped. Only files on this computer.
static void takeFile(Yabgu *y, GFile *file) {
    char *path = g_file_get_path(file);
    if (!path) {
        status(y, BAD, "Yabgu can only open files that are on this computer.");
        return;
    }
    if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
        char *name = shownName(path);
        status(y, BAD, "“%s” isn't a file. Choose a file, not a folder.", name);
        g_free(name);
        g_free(path);
        return;
    }
    setFile(y, path);
    status(y, NOTE, " ");
    g_free(path);
}

static void fieldError(Yabgu *y, GtkWidget *field, const char *help) {
    gtk_widget_add_css_class(field, "error");
    gtk_widget_grab_focus(field);
    status(y, BAD, "%s", help);
}

static void onFieldChanged(GtkEditable *field, Yabgu *y) {
    (void)y;
    gtk_widget_remove_css_class(GTK_WIDGET(field), "error");
}

static void setBusy(Yabgu *y, gboolean on) {
    GtkWidget *widgets[] = {y->choose, y->encrypt, y->decrypt, y->seed, y->key};
    for (size_t i = 0; i < G_N_ELEMENTS(widgets); i++) gtk_widget_set_sensitive(widgets[i], !on);
    gtk_widget_set_visible(y->progressRow, on);
    gtk_widget_set_sensitive(y->cancel, TRUE);
    if (on) {
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(y->progress), 0);
        gtk_widget_grab_focus(y->cancel);
    }
}

/* ---------- the clipboard (a seed or key, copied while shown) ---------- */

static GdkClipboard *clipboardOf(Yabgu *y) {
    return gtk_widget_get_clipboard(y->window);
}

// Stops the timer and lets go of the last copy, leaving the clipboard as it is.
static void forgetCopied(Yabgu *y) {
    if (y->clearTimer) {
        g_source_remove(y->clearTimer);
        y->clearTimer = 0;
    }
    g_clear_object(&y->copied);
}

// Clears a seed or key that Yabgu copied, if it's still on the clipboard.
static void clearCopied(Yabgu *y) {
    if (y->copied && y->window) {
        GdkClipboard *clipboard = clipboardOf(y);
        if (gdk_clipboard_get_content(clipboard) == y->copied) gdk_clipboard_set_content(clipboard, NULL);
    }
    forgetCopied(y);
}

static gboolean onClearTimer(gpointer data) {
    Yabgu *y = data;
    y->clearTimer = 0;
    gboolean ours = y->copied && gdk_clipboard_get_content(clipboardOf(y)) == y->copied;
    clearCopied(y);
    if (ours && !y->running) status(y, NOTE, "Yabgu cleared the copied text from the clipboard.");
    return G_SOURCE_REMOVE;
}

// A clipboard entry that carries no text, only a mark for clipboard tools.
static GdkContentProvider *mark(const char *type, const void *value, size_t size) {
    GBytes *bytes = g_bytes_new_static(value, size);
    GdkContentProvider *p = gdk_content_provider_new_for_bytes(type, bytes);
    g_bytes_unref(bytes);
    return p;
}

// Puts a seed or key on the clipboard with marks that ask clipboard history
// tools to skip it, and clears it again after CLEAR_SECONDS.
static void putOnClipboard(Yabgu *y, const char *text) {
    // The new copy replaces the old one in one step. (Emptying the clipboard
    // first and filling it right after breaks the second copy on X11.)
    forgetCopied(y);
    static const guint32 no = 0;
    GdkContentProvider *parts[] = {
        gdk_content_provider_new_typed(G_TYPE_STRING, text),
#ifdef G_OS_WIN32
        // Windows: keep it out of clipboard history (Win+V) and cloud sync
        mark("ExcludeClipboardContentFromMonitorProcessing", &no, sizeof(no)),
        mark("CanIncludeInClipboardHistory", &no, sizeof(no)),
        mark("CanUploadToCloudClipboard", &no, sizeof(no)),
#else
        // Linux: the mark password managers use. Tools that look for it
        // (wl-paste --watch, so cliphist and the like) skip the copy. KDE's
        // clipboard also reads the mark's value, which GTK 4 won't hand out
        // (it only serves types with a "/"), so KDE may keep the copy.
        mark("x-kde-passwordManagerHint", "secret", 6),
#endif
    };
    (void)no;
    y->copied = gdk_content_provider_new_union(parts, G_N_ELEMENTS(parts));
    gdk_clipboard_set_content(clipboardOf(y), y->copied);
    y->clearTimer = g_timeout_add_seconds(CLEAR_SECONDS, onClearTimer, y);
}

// Copying from the seed or key field. While a field is hidden, GTK refuses
// to copy it at all; once the eye button shows it, a copy gets the care above.
static void copyField(GtkText *text, Yabgu *y, gboolean cut) {
    if (!gtk_text_get_visibility(text)) return;          // hidden: GTK's own refusal runs
    g_signal_stop_emission_by_name(text, cut ? "cut-clipboard" : "copy-clipboard");
    int start, end;
    if (!gtk_editable_get_selection_bounds(GTK_EDITABLE(text), &start, &end)) return;
    char *chars = gtk_editable_get_chars(GTK_EDITABLE(text), start, end);
    putOnClipboard(y, chars);
    status(y, NOTE, "Copied. Yabgu clears it from the clipboard in %d seconds.", CLEAR_SECONDS);
    wipeFree(chars);
    if (cut && gtk_editable_get_editable(GTK_EDITABLE(text))) gtk_editable_delete_selection(GTK_EDITABLE(text));
}

static void onFieldCopy(GtkText *text, Yabgu *y) { copyField(text, y, FALSE); }
static void onFieldCut(GtkText *text, Yabgu *y) { copyField(text, y, TRUE); }

/* ---------- choosing a file ---------- */

static void onChosen(GObject *source, GAsyncResult *result, gpointer data) {
    Yabgu *y = data;
    GFile *file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, NULL);
    if (file && y->window && !y->running) takeFile(y, file);
    g_clear_object(&file);
}

static void onChoose(GtkButton *button, Yabgu *y) {
    (void)button;
    GtkFileDialog *dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Choose a File to Encrypt or Decrypt");
    gtk_file_dialog_set_modal(dialog, TRUE);
    if (y->path) {
        char *dir = g_path_get_dirname(y->path);
        GFile *folder = g_file_new_for_path(dir);
        gtk_file_dialog_set_initial_folder(dialog, folder);
        g_object_unref(folder);
        g_free(dir);
    }
    gtk_file_dialog_open(dialog, GTK_WINDOW(y->window), NULL, onChosen, y);
    g_object_unref(dialog);
}

static gboolean onDrop(GtkDropTarget *target, const GValue *value, double x, double yPos, Yabgu *y) {
    (void)target;
    (void)x;
    (void)yPos;
    if (y->running || !G_VALUE_HOLDS(value, G_TYPE_FILE)) return FALSE;
    takeFile(y, g_value_get_object(value));
    return TRUE;
}

/* ---------- encrypting and decrypting ---------- */

static void jobFree(gpointer data) {
    Job *job = data;
    g_free(job->in);
    g_free(job->out);
    wipeFree(job->seed);
    wipeFree(job->key);
    yabgu_wipe(job, sizeof(*job));
    g_free(job);
}

// Runs on the worker thread, about once per megabyte.
static int onProgress(void *user, YabguStage stage, double fraction) {
    Job *job = user;
    g_atomic_int_set(&job->stage, (gint)stage);
    g_atomic_int_set(&job->permille, (gint)(fraction * 1000));
    return g_atomic_int_get(&job->cancel);
}

// Runs on the worker thread.
static void jobRun(GTask *task, gpointer source, gpointer data, GCancellable *cancellable) {
    (void)source;
    (void)cancellable;
    Job *job = data;
    job->result = yabgu_crypt_file(job->in, job->out, job->seed, job->key, job->decrypt, onProgress, job,
                                   &job->error, &job->deleteError);
    g_task_return_boolean(task, TRUE);
}

// The progress bar follows the worker, ten times a second.
static gboolean onProgressTimer(gpointer data) {
    Yabgu *y = data;
    Job *job = y->running;
    if (!job) return G_SOURCE_CONTINUE;
    GtkProgressBar *bar = GTK_PROGRESS_BAR(y->progress);
    if (g_atomic_int_get(&job->cancel)) {
        gtk_progress_bar_set_text(bar, "Cancelling…");
    } else if (g_atomic_int_get(&job->stage) == YABGU_STRETCHING) {
        gtk_progress_bar_set_text(bar, "Stretching your seed and key…");
        gtk_progress_bar_pulse(bar);
    } else {
        int permille = g_atomic_int_get(&job->permille);
        char *text = g_strdup_printf("%s… %d%%", job->decrypt ? "Decrypting" : "Encrypting", permille / 10);
        gtk_progress_bar_set_fraction(bar, permille / 1000.0);
        gtk_progress_bar_set_text(bar, text);
        g_free(text);
    }
    return G_SOURCE_CONTINUE;
}

// Back on the window's thread.
static void jobDone(GObject *source, GAsyncResult *result, gpointer data) {
    (void)source;
    Yabgu *y = data;
    Job *job = g_task_get_task_data(G_TASK(result));
    y->running = NULL;
    if (y->progressTimer) g_source_remove(y->progressTimer);
    y->progressTimer = 0;
    setBusy(y, FALSE);
    if (y->closeWhenDone) {
        gtk_window_close(GTK_WINDOW(y->window));
        return;
    }

    char *in = shownName(job->in), *out = shownName(job->out);
    const char *why = g_strerror(job->error);
    switch (job->result) {
    case YABGU_OK:
        setFile(y, job->out);       // the new file, ready for the next step
        if (job->deleteError) {
            status(y, BAD, "%s and saved as “%s”, but the original “%s” couldn't be deleted (%s). "
                   "Please delete it yourself.", job->decrypt ? "Decrypted" : "Encrypted", out, in,
                   g_strerror(job->deleteError));
        } else if (job->decrypt) {
            status(y, GOOD, "Decrypted and saved as “%s”; “%s” was deleted. If it's garbage, the seed or "
                   "key was wrong: encrypt it with the same ones to get “%s” back.", out, in, in);
        } else {
            status(y, GOOD, "Encrypted and saved as “%s”; the original was deleted.", out);
        }
        break;
    case YABGU_BAD_SEED:
        fieldError(y, y->seed, SEED_HELP);
        break;
    case YABGU_BAD_KEY:
        fieldError(y, y->key, KEY_HELP);
        break;
    case YABGU_NOT_YABGU:
        status(y, BAD, "Only files whose names end with “.yabgu” can be decrypted.");
        break;
    case YABGU_NO_INPUT:
        status(y, BAD, "Couldn't open “%s” (%s).", in, why);
        break;
    case YABGU_NOT_A_FILE:
        status(y, BAD, "“%s” isn't a regular file. If it's a link, choose the file it points to.", in);
        break;
    case YABGU_OUTPUT_EXISTS:
        status(y, BAD, "“%s” already exists. Move or rename it first.", out);
        break;
    case YABGU_NO_OUTPUT:
        status(y, BAD, "Couldn't create “%s” (%s). Nothing was changed.", out, why);
        break;
    case YABGU_READ_FAILED:
        status(y, BAD, "Couldn't read “%s” (%s). Nothing was changed.", in, why);
        break;
    case YABGU_WRITE_FAILED:
        status(y, BAD, "Couldn't write “%s” (%s). It was removed, and “%s” was left as it was.", out, why, in);
        break;
    case YABGU_NO_MEMORY:
        status(y, BAD, "Not enough free memory. Yabgu needs about 350 MB. Close some apps and try again.");
        break;
    case YABGU_KDF_FAILED:
        status(y, BAD, "Argon2id failed, so nothing was changed. Try again.");
        break;
    case YABGU_CANCELLED:
        status(y, NOTE, "Cancelled. Nothing was changed.");
        break;
    }
    g_free(in);
    g_free(out);
}

static void startJob(Yabgu *y, int decrypt) {
    if (y->running) return;
    if (!y->path) {
        status(y, NOTE, "Choose a file first.");
        gtk_widget_grab_focus(y->choose);
        return;
    }
    gtk_widget_remove_css_class(y->seed, "error");
    gtk_widget_remove_css_class(y->key, "error");
    char *out = NULL;
    if (yabgu_output_name(y->path, decrypt, &out) != YABGU_OK) {
        status(y, BAD, "Only files whose names end with “.yabgu” can be decrypted.");
        return;
    }
    if (g_file_test(out, G_FILE_TEST_EXISTS) || g_file_test(out, G_FILE_TEST_IS_SYMLINK)) {
        char *name = shownName(out);
        status(y, BAD, "“%s” already exists. Move or rename it first.", name);
        g_free(name);
        free(out);
        return;
    }

    // The same checks the engine makes, but before the slow part.
    const char *seed = gtk_editable_get_text(GTK_EDITABLE(y->seed));
    const char *key = gtk_editable_get_text(GTK_EDITABLE(y->key));
    if (yabgu_check_seed(seed) != YABGU_OK) {
        fieldError(y, y->seed, SEED_HELP);
        free(out);
        return;
    }
    if (yabgu_check_key(key) != YABGU_OK) {
        fieldError(y, y->key, KEY_HELP);
        free(out);
        return;
    }

    Job *job = g_new0(Job, 1);
    job->in = g_strdup(y->path);
    job->out = g_strdup(out);
    free(out);
    job->seed = g_strdup(seed);
    job->key = g_strdup(key);
    job->decrypt = decrypt;
    job->stage = YABGU_STRETCHING;

    y->running = job;
    setBusy(y, TRUE);
    status(y, NOTE, " ");
    onProgressTimer(y);
    y->progressTimer = g_timeout_add(100, onProgressTimer, y);
    GTask *task = g_task_new(NULL, NULL, jobDone, y);
    g_task_set_task_data(task, job, jobFree);
    g_task_run_in_thread(task, jobRun);
    g_object_unref(task);
}

static void onEncrypt(GtkButton *button, Yabgu *y) {
    (void)button;
    startJob(y, 0);
}

static void onDecrypt(GtkButton *button, Yabgu *y) {
    (void)button;
    startJob(y, 1);
}

static void onCancel(GtkButton *button, Yabgu *y) {
    (void)button;
    if (!y->running) return;
    g_atomic_int_set(&y->running->cancel, 1);
    gtk_widget_set_sensitive(y->cancel, FALSE);
    onProgressTimer(y);
}

/* ---------- the window ---------- */

static gboolean onCloseRequest(GtkWindow *window, Yabgu *y) {
    (void)window;
    if (y->running) {           // stop the job first: it deletes its half-made file
        y->closeWhenDone = TRUE;
        g_atomic_int_set(&y->running->cancel, 1);
        gtk_widget_set_sensitive(y->cancel, FALSE);
        return TRUE;
    }
    clearCopied(y);             // a copied seed or key doesn't outlive Yabgu
    return FALSE;
}

static void onDestroy(GtkWidget *window, Yabgu *y) {
    (void)window;
    y->window = NULL;
}

#ifndef G_OS_WIN32
/* ---------- adding Yabgu to the app menu (Linux) ---------- */

// The Linux download is one file you can run from anywhere. "Add to App
// Menu" (or "yabgu --install") makes it a proper app for you alone, with no
// root needed, by the freedesktop.org rules every Linux desktop follows:
//   ~/.local/bin/yabgu                                      a copy of the program
//   ~/.local/share/applications/io.github.kyzenia.Yabgu.desktop             the menu entry
//   ~/.local/share/icons/hicolor/NxN/apps/io.github.kyzenia.Yabgu.png       the icon
//   ~/.local/share/mime/packages/io.github.kyzenia.Yabgu.xml  ".yabgu" files as a
//                                      file type of their own, with the Y as icon
// The menu entry is named after the app ID, which is how GNOME and KDE match
// a window to its entry (for the icon in the dock and Alt+Tab). "Remove from
// App Menu" (or "yabgu --uninstall") deletes exactly these files again.

#define MIME_TYPE "application/x-yabgu"
#define MIME_ICON "application-x-yabgu"

static const int ICON_SIZES[] = {16, 24, 32, 48, 64, 128, 256};

static char *binPath(void) {
    return g_build_filename(g_get_home_dir(), ".local", "bin", "yabgu", NULL);
}

static char *desktopPath(void) {
    return g_build_filename(g_get_user_data_dir(), "applications", APP_ID ".desktop", NULL);
}

static char *iconPath(int size, const char *kind, const char *name) {
    char *dir = g_strdup_printf("%dx%d", size, size);
    char *file = g_strconcat(name, ".png", NULL);
    char *path = g_build_filename(g_get_user_data_dir(), "icons", "hicolor", dir, kind, file, NULL);
    g_free(file);
    g_free(dir);
    return path;
}

static gboolean menuEntryExists(void) {
    char *path = desktopPath();
    gboolean exists = g_file_test(path, G_FILE_TEST_EXISTS);
    g_free(path);
    return exists;
}

// Whether the file at path is a copy of this app (any version): it has the
// app ID inside. Another program called "yabgu" in ~/.local/bin (the old
// command-line Yabgu, say) is never replaced or deleted.
static gboolean isOurs(const char *path) {
    char *bytes = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path, &bytes, &len, NULL)) return FALSE;
    static const char id[] = APP_ID;
    const size_t n = sizeof(id) - 1;
    gboolean found = FALSE;
    for (const char *p = bytes; !found && len >= n && (gsize)(p - bytes) <= len - n; p++) {
        p = memchr(p, id[0], len - n + 1 - (gsize)(p - bytes));
        if (!p) break;
        found = memcmp(p, id, n) == 0;
    }
    g_free(bytes);
    return found;
}

// A path as a desktop entry's Exec line wants it: in double quotes, with ",
// `, $ and \ escaped by a backslash, that backslash escaped once more for
// the file, and % doubled.
static char *execQuoted(const char *path) {
    GString *s = g_string_new("\"");
    for (const char *p = path; *p; p++) {
        if (*p == '\\') g_string_append(s, "\\\\\\\\");       // a backslash: four in the file
        else if (strchr("\"`$", *p)) g_string_append_printf(s, "\\\\%c", *p);
        else if (*p == '%') g_string_append(s, "%%");
        else g_string_append_c(s, *p);
    }
    g_string_append_c(s, '"');
    return g_string_free(s, FALSE);
}

// Runs a helper that refreshes the desktop's caches, if it's there. Nothing
// depends on it: desktops also notice the new files on their own.
static void refresh(const char *program, const char *dir) {
    char *found = g_find_program_in_path(program);
    if (!found) return;
    char *argv[] = {found, (char *)dir, NULL};
    g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                 NULL, NULL, NULL, NULL, NULL, NULL);
    g_free(found);
}

static gboolean writeFile(const char *path, const void *data, gsize len, int mode, GError **error) {
    char *dir = g_path_get_dirname(path);
    int ok = g_mkdir_with_parents(dir, 0755);
    g_free(dir);
    if (ok != 0) {
        int e = errno;
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(e), "%s", g_strerror(e));
        return FALSE;
    }
    // Written to a new file next to it, then renamed over it, so a copy of
    // the program that's running right now keeps working.
    if (!g_file_set_contents_full(path, data, (gssize)len, G_FILE_SET_CONTENTS_CONSISTENT, mode, error))
        return FALSE;
    return TRUE;
}

// Returns NULL on success, or why it failed (free it with g_free()).
// *where gets the program's new path.
static char *installForMe(char **where) {
    GError *error = NULL;
    char *message = NULL;
    char *target = binPath(), *desktop = desktopPath();
    *where = g_strdup(target);

    // The menu entry can't hold a path with a line break or other control
    // character in it.
    for (const char *p = target; *p; p++) {
        if ((unsigned char)*p < 0x20 || *p == 0x7f) {
            g_set_error(&error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "your home folder's path has a control character in it");
            goto failed;
        }
    }

    // 1. The program itself, unless this already is that copy.
    char *self = g_file_read_link("/proc/self/exe", &error);
    if (!self) goto failed;
    char *realTarget = realpath(target, NULL);
    gboolean same = realTarget && strcmp(realTarget, self) == 0;
    free(realTarget);
    GStatBuf st;
    if (!same && g_lstat(target, &st) == 0 && !isOurs(target)) {
        g_set_error(&error, G_FILE_ERROR, G_FILE_ERROR_EXIST,
                    "%s is another program, not Yabgu. Move or rename it first", target);
        g_free(self);
        goto failed;
    }
    if (!same) {
        char *bytes = NULL;
        gsize len = 0;
        // Read through /proc/self/exe itself: that works even if the file
        // this was started from has been moved, replaced or deleted since.
        gboolean ok = g_file_get_contents("/proc/self/exe", &bytes, &len, &error) &&
                      writeFile(target, bytes, len, 0755, &error);
        g_free(bytes);
        if (!ok) {
            g_free(self);
            goto failed;
        }
    }
    g_free(self);

    // 2. The icons, from the copies built into the program.
    for (size_t i = 0; i < G_N_ELEMENTS(ICON_SIZES); i++) {
        int n = ICON_SIZES[i];
        char *res = g_strdup_printf("/io/github/kyzenia/Yabgu/icons/%dx%d/apps/" APP_ID ".png", n, n);
        GBytes *png = g_resources_lookup_data(res, G_RESOURCE_LOOKUP_FLAGS_NONE, &error);
        g_free(res);
        if (!png) goto failed;
        gsize len = 0;
        const void *data = g_bytes_get_data(png, &len);
        char *path = iconPath(n, "apps", APP_ID);
        gboolean ok = writeFile(path, data, len, 0644, &error);
        g_free(path);
        if (ok) {
            path = iconPath(n, "mimetypes", MIME_ICON);
            ok = writeFile(path, data, len, 0644, &error);
            g_free(path);
        }
        g_bytes_unref(png);
        if (!ok) goto failed;
    }

    // ".yabgu" files as a file type of their own, opened by Yabgu.
    char *mime = g_build_filename(g_get_user_data_dir(), "mime", "packages", APP_ID ".xml", NULL);
    static const char MIME_XML[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<mime-info xmlns=\"http://www.freedesktop.org/standards/shared-mime-info\">\n"
        "  <mime-type type=\"" MIME_TYPE "\">\n"
        "    <comment>Yabgu encrypted file</comment>\n"
        "    <icon name=\"" MIME_ICON "\"/>\n"
        "    <glob pattern=\"*.yabgu\"/>\n"
        "  </mime-type>\n"
        "</mime-info>\n";
    gboolean mimeOk = writeFile(mime, MIME_XML, strlen(MIME_XML), 0644, &error);
    g_free(mime);
    if (!mimeOk) goto failed;
    char *mimeDir = g_build_filename(g_get_user_data_dir(), "mime", NULL);
    refresh("update-mime-database", mimeDir);
    g_free(mimeDir);

    // 3. The menu entry, pointing at the copy by its full path (so it works
    // even where ~/.local/bin isn't on the PATH).
    char *exec = execQuoted(target);
    char *entry = g_strdup_printf(
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Yabgu\n"
        "GenericName=File Encryption\n"
        "Comment=Encrypt and decrypt files with your own seed and key\n"
        "Exec=%s %%f\n"
        "Icon=" APP_ID "\n"
        "Terminal=false\n"
        "Categories=Utility;\n"
        "Keywords=encrypt;decrypt;cipher;file;\n"
        "MimeType=" MIME_TYPE ";\n"
        "StartupNotify=true\n"
        "StartupWMClass=yabgu\n", exec);
    gboolean ok = writeFile(desktop, entry, strlen(entry), 0644, &error);
    g_free(entry);
    g_free(exec);
    if (!ok) goto failed;

    char *apps = g_path_get_dirname(desktop);
    refresh("update-desktop-database", apps);
    g_free(apps);
    char *hicolor = g_build_filename(g_get_user_data_dir(), "icons", "hicolor", NULL);
    char *index = g_build_filename(hicolor, "index.theme", NULL);
    if (g_file_test(index, G_FILE_TEST_EXISTS)) refresh("gtk-update-icon-cache", hicolor);
    g_free(index);
    g_free(hicolor);
    g_free(target);
    g_free(desktop);
    return NULL;

failed:
    message = g_strdup(error ? error->message : "unknown error");
    g_clear_error(&error);
    g_free(target);
    g_free(desktop);
    return message;
}

static int removeIfThere(const char *path, GString *problems) {
    if (g_remove(path) == 0 || errno == ENOENT) return 0;
    if (problems->len) g_string_append(problems, "; ");
    g_string_append_printf(problems, "%s: %s", path, g_strerror(errno));
    return -1;
}

// Returns NULL on success, or what couldn't be removed (free it with g_free()).
static char *uninstallForMe(void) {
    GString *problems = g_string_new(NULL);
    char *path = desktopPath();
    removeIfThere(path, problems);
    g_free(path);
    for (size_t i = 0; i < G_N_ELEMENTS(ICON_SIZES); i++) {
        path = iconPath(ICON_SIZES[i], "apps", APP_ID);
        removeIfThere(path, problems);
        g_free(path);
        path = iconPath(ICON_SIZES[i], "mimetypes", MIME_ICON);
        removeIfThere(path, problems);
        g_free(path);
    }
    path = g_build_filename(g_get_user_data_dir(), "mime", "packages", APP_ID ".xml", NULL);
    removeIfThere(path, problems);
    g_free(path);
    char *mimeDir = g_build_filename(g_get_user_data_dir(), "mime", NULL);
    refresh("update-mime-database", mimeDir);
    g_free(mimeDir);
    path = binPath();
    GStatBuf st;
    if (g_lstat(path, &st) == 0 && !isOurs(path)) {
        if (problems->len) g_string_append(problems, "; ");
        g_string_append_printf(problems, "%s was left alone: it's another program, not Yabgu", path);
    } else {
        removeIfThere(path, problems);
    }
    g_free(path);
    char *apps = g_build_filename(g_get_user_data_dir(), "applications", NULL);
    refresh("update-desktop-database", apps);
    g_free(apps);
    if (problems->len == 0) {
        g_string_free(problems, TRUE);
        return NULL;
    }
    return g_string_free(problems, FALSE);
}

// Shows "Add to App Menu" or "Remove from App Menu", whichever fits.
static void updateInstallActions(void) {
    GApplication *app = g_application_get_default();
    if (!app) return;
    gboolean there = menuEntryExists();
    g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "install")), !there);
    g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "uninstall")), there);
}

static void onInstall(GSimpleAction *action, GVariant *parameter, gpointer data) {
    (void)action;
    (void)parameter;
    Yabgu *y = data;
    char *where = NULL;
    char *problem = installForMe(&where);
    if (problem) status(y, BAD, "Couldn't add Yabgu to your app menu: %s", problem);
    else status(y, GOOD, "Added Yabgu to your app menu. It runs from %s now, so you can delete the file you downloaded.", where);
    g_free(problem);
    g_free(where);
    updateInstallActions();
}

static void onUninstall(GSimpleAction *action, GVariant *parameter, gpointer data) {
    (void)action;
    (void)parameter;
    Yabgu *y = data;
    char *problem = uninstallForMe();
    if (problem) status(y, BAD, "Couldn't remove everything: %s", problem);
    else status(y, GOOD, "Removed Yabgu from your app menu, with its copy in ~/.local/bin.");
    g_free(problem);
    updateInstallActions();
}

// "yabgu --install" and "yabgu --uninstall", for a terminal.
static int onLocalOptions(GApplication *app, GVariantDict *options, gpointer data) {
    (void)app;
    (void)data;
    if (g_variant_dict_contains(options, "install")) {
        char *where = NULL;
        char *problem = installForMe(&where);
        if (problem) g_printerr("Couldn't add Yabgu to your app menu: %s\n", problem);
        else g_print("Added Yabgu to your app menu. It runs from %s now.\n", where);
        int rc = problem ? 1 : 0;
        g_free(problem);
        g_free(where);
        return rc;
    }
    if (g_variant_dict_contains(options, "uninstall")) {
        char *problem = uninstallForMe();
        if (problem) g_printerr("Couldn't remove everything: %s\n", problem);
        else g_print("Removed Yabgu from your app menu, with its copy in ~/.local/bin.\n");
        int rc = problem ? 1 : 0;
        g_free(problem);
        return rc;
    }
    return -1;                  // go on and open the window
}
#endif

static void onAbout(GSimpleAction *action, GVariant *parameter, gpointer data) {
    (void)action;
    (void)parameter;
    Yabgu *y = data;
    static const char *authors[] = {"kyzenia", NULL};
    static const char *builtWith[] = {
        "Argon2 reference code by Daniel Dinu, Dmitry Khovratovich, Jean-Philippe Aumasson "
        "and Samuel Neves (CC0 / Apache 2.0)",
        "BLAKE2b by Jean-Philippe Aumasson, Samuel Neves, Zooko Wilcox-O'Hearn and "
        "Christian Winnerlein (comes with Argon2)",
        "xoshiro256** and splitmix64 by David Blackman and Sebastiano Vigna",
        "GTK https://gtk.org",
        NULL
    };
    GtkWidget *about = gtk_about_dialog_new();
    GtkAboutDialog *d = GTK_ABOUT_DIALOG(about);
    gtk_about_dialog_set_program_name(d, "Yabgu");
    gtk_about_dialog_set_version(d, YABGU_VERSION);
    gtk_about_dialog_set_comments(d, "File encryption with your own seed and key.\nNothing leaves your computer.");
    gtk_about_dialog_set_website(d, "https://github.com/kyzenia/arc-yabgu");
    gtk_about_dialog_set_website_label(d, "Source code");
    gtk_about_dialog_set_copyright(d, "© 2026 kyzenia");
    gtk_about_dialog_set_license_type(d, GTK_LICENSE_MIT_X11);
    gtk_about_dialog_set_authors(d, authors);
    gtk_about_dialog_add_credit_section(d, "Built with", builtWith);
    gtk_about_dialog_set_logo_icon_name(d, APP_ID);
    if (y->window) gtk_window_set_transient_for(GTK_WINDOW(about), GTK_WINDOW(y->window));
    gtk_window_set_modal(GTK_WINDOW(about), TRUE);
    gtk_window_present(GTK_WINDOW(about));
}

static void onQuit(GSimpleAction *action, GVariant *parameter, gpointer data) {
    (void)action;
    (void)parameter;
    Yabgu *y = data;
    if (y->window) gtk_window_close(GTK_WINDOW(y->window));
}

static const char *CSS =
    "entry.error:focus-within { outline-color: rgba(204, 0, 0, 0.5); }\n"
    ".drop { border: 2px dashed rgba(128, 128, 128, 0.45); border-radius: 12px; padding: 18px 12px; }\n"
    ".file-name { font-weight: bold; font-size: 1.15em; }\n";

// The Android apps' colors (Material 3 steel gray, the same on every
// computer, like Bilge) instead of GTK's blue: the button that fits the
// chosen file is filled with the main color, the other is the softer
// "tonal" one. One set for light windows, one for dark.
static const char *COLORS_LIGHT =
    "button.suggested-action:not(:disabled) { color: #FFFFFF; border-color: #47545C; background-image: image(#536068); }\n"
    "button.suggested-action:hover:not(:disabled) { background-image: image(#5E6B73); }\n"
    "button.suggested-action:active:not(:disabled) { background-image: image(#47545C); }\n"
    "button.tonal:not(:disabled) { color: #40484C; border-color: #C9D1D6; background-image: image(#DCE4E9); }\n"
    "button.tonal:hover:not(:disabled) { background-image: image(#D2DADF); }\n"
    "button.tonal:active:not(:disabled) { background-image: image(#C6CED3); }\n"
    "entry:focus-within:not(.error), button:focus-visible { outline-color: rgba(83, 96, 104, 0.5); }\n"
    "text > selection:focus-within { background-color: rgba(83, 96, 104, 0.3); }\n"
    "progressbar > trough > progress { background-color: #536068; border-color: #47545C; }\n"
    ".drop:drop(active) { border-color: #536068; background-color: rgba(83, 96, 104, 0.10); }\n"
    "label.success { color: #536068; }\n";

static const char *COLORS_DARK =
    "button.suggested-action:not(:disabled) { color: #253239; border-color: #A9B8C0; background-image: image(#BAC9D1); }\n"
    "button.suggested-action:hover:not(:disabled) { background-image: image(#C6D3DA); }\n"
    "button.suggested-action:active:not(:disabled) { background-image: image(#A9B8C0); }\n"
    "button.tonal:not(:disabled) { color: #DCE4E9; border-color: #4C5458; background-image: image(#40484C); }\n"
    "button.tonal:hover:not(:disabled) { background-image: image(#4A5256); }\n"
    "button.tonal:active:not(:disabled) { background-image: image(#363E42); }\n"
    "entry:focus-within:not(.error), button:focus-visible { outline-color: rgba(186, 201, 209, 0.5); }\n"
    "text > selection:focus-within { background-color: rgba(186, 201, 209, 0.3); }\n"
    "progressbar > trough > progress { background-color: #BAC9D1; border-color: #A9B8C0; }\n"
    ".drop:drop(active) { border-color: #BAC9D1; background-color: rgba(186, 201, 209, 0.10); }\n"
    "label.success { color: #BAC9D1; }\n";

static void loadCss(GtkCssProvider *provider, const char *css) {
#if GTK_CHECK_VERSION(4, 12, 0)
    gtk_css_provider_load_from_string(provider, css);
#else
    gtk_css_provider_load_from_data(provider, css, -1);
#endif
}

// Whether GTK draws the window dark (the system's dark mode, or a dark theme).
static gboolean drawnDark(void) {
    GtkSettings *settings = gtk_settings_get_default();
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(settings), "gtk-interface-color-scheme")) {
        int scheme = 0;                         // GTK 4.20 and later
        g_object_get(settings, "gtk-interface-color-scheme", &scheme, NULL);
        if (scheme == 2) return TRUE;           // GTK_INTERFACE_COLOR_SCHEME_DARK
    }
    gboolean dark = FALSE;
    char *theme = NULL;
    g_object_get(settings, "gtk-application-prefer-dark-theme", &dark, "gtk-theme-name", &theme, NULL);
    const char *forced = g_getenv("GTK_THEME");
    char *names = g_ascii_strdown(theme ? theme : "", -1);
    char *forcedLower = g_ascii_strdown(forced ? forced : "", -1);
    if (strstr(names, "dark") || strstr(forcedLower, "dark")) dark = TRUE;
    g_free(names);
    g_free(forcedLower);
    g_free(theme);
    return dark;
}

static void onThemeChanged(GtkSettings *settings, GParamSpec *pspec, Yabgu *y) {
    (void)settings;
    (void)pspec;
    loadCss(y->colors, drawnDark() ? COLORS_DARK : COLORS_LIGHT);
}

static GtkWidget *field(const char *placeholder, Yabgu *y) {
    GtkWidget *entry = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(entry), TRUE);
    g_object_set(entry, "placeholder-text", placeholder, NULL);
    gtk_editable_set_enable_undo(GTK_EDITABLE(entry), FALSE);
    gtk_widget_set_hexpand(entry, TRUE);
    g_signal_connect(entry, "changed", G_CALLBACK(onFieldChanged), y);
    GtkEditable *inner = gtk_editable_get_delegate(GTK_EDITABLE(entry));
    if (GTK_IS_TEXT(inner)) {
        GtkText *text = GTK_TEXT(inner);
        // No emoji picker (it saves picked emoji to GTK's settings).
        gtk_text_set_input_hints(text, gtk_text_get_input_hints(text) | GTK_INPUT_HINT_NO_EMOJI);
        g_signal_connect(text, "copy-clipboard", G_CALLBACK(onFieldCopy), y);
        g_signal_connect(text, "cut-clipboard", G_CALLBACK(onFieldCut), y);
    }
    return entry;
}

static void buildWindow(GtkApplication *app, Yabgu *y) {
    GdkDisplay *display = gdk_display_get_default();
    GtkCssProvider *css = gtk_css_provider_new();
    loadCss(css, CSS);
    gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    y->colors = gtk_css_provider_new();
    onThemeChanged(NULL, NULL, y);
    gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(y->colors),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    GtkSettings *settings = gtk_settings_get_for_display(display);
    g_signal_connect(settings, "notify::gtk-application-prefer-dark-theme", G_CALLBACK(onThemeChanged), y);
    g_signal_connect(settings, "notify::gtk-theme-name", G_CALLBACK(onThemeChanged), y);
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(settings), "gtk-interface-color-scheme"))
        g_signal_connect(settings, "notify::gtk-interface-color-scheme", G_CALLBACK(onThemeChanged), y);

    // The app icon (a white Y on black, like Bilge's B), built in from icons/ by build.sh.
    gtk_window_set_default_icon_name(APP_ID);

    y->window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(y->window), "Yabgu");
    gtk_window_set_default_size(GTK_WINDOW(y->window), 560, 500);
    g_signal_connect(y->window, "close-request", G_CALLBACK(onCloseRequest), y);
    g_signal_connect(y->window, "destroy", G_CALLBACK(onDestroy), y);

    // Header bar with a menu: About and Quit.
    GtkWidget *header = gtk_header_bar_new();
    GMenu *menu = g_menu_new();
#ifndef G_OS_WIN32
    // Only one of these shows: the one that fits.
    for (int i = 0; i < 2; i++) {
        GMenuItem *mi = g_menu_item_new(i == 0 ? "Add to App Menu" : "Remove from App Menu",
                                        i == 0 ? "app.install" : "app.uninstall");
        g_menu_item_set_attribute(mi, "hidden-when", "s", "action-disabled");
        g_menu_append_item(menu, mi);
        g_object_unref(mi);
    }
#endif
    g_menu_append(menu, "About Yabgu", "app.about");
    g_menu_append(menu, "Quit", "app.quit");
    GtkWidget *menuButton = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menuButton), "open-menu-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menuButton), G_MENU_MODEL(menu));
    gtk_widget_set_tooltip_text(menuButton, "Menu");
    g_object_unref(menu);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), menuButton);
    gtk_window_set_titlebar(GTK_WINDOW(y->window), header);

    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(page, 18);
    gtk_widget_set_margin_bottom(page, 18);
    gtk_widget_set_margin_start(page, 18);
    gtk_widget_set_margin_end(page, 18);
    gtk_window_set_child(GTK_WINDOW(y->window), page);

    // The file: a drop area with the file's name, size and folder.
    y->drop = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(y->drop, "drop");
    gtk_widget_set_vexpand(y->drop, TRUE);
    GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_valign(inner, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand(inner, TRUE);
    y->icon = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(y->icon), 48);
    y->fileName = gtk_label_new(NULL);
    gtk_widget_add_css_class(y->fileName, "file-name");
    gtk_label_set_ellipsize(GTK_LABEL(y->fileName), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_selectable(GTK_LABEL(y->fileName), FALSE);
    y->fileInfo = gtk_label_new(NULL);
    gtk_widget_add_css_class(y->fileInfo, "dim-label");
    gtk_label_set_ellipsize(GTK_LABEL(y->fileInfo), PANGO_ELLIPSIZE_START);
    y->choose = gtk_button_new_with_mnemonic("_Choose File…");
    gtk_widget_set_halign(y->choose, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(y->choose, 6);
    g_signal_connect(y->choose, "clicked", G_CALLBACK(onChoose), y);
    gtk_box_append(GTK_BOX(inner), y->icon);
    gtk_box_append(GTK_BOX(inner), y->fileName);
    gtk_box_append(GTK_BOX(inner), y->fileInfo);
    gtk_box_append(GTK_BOX(inner), y->choose);
    gtk_box_append(GTK_BOX(y->drop), inner);
    gtk_box_append(GTK_BOX(page), y->drop);
    gtk_accessible_update_property(GTK_ACCESSIBLE(y->fileName), GTK_ACCESSIBLE_PROPERTY_LABEL, "File", -1);

    // Drops work anywhere on the window.
    GtkDropTarget *target = gtk_drop_target_new(G_TYPE_FILE, GDK_ACTION_COPY);
    g_signal_connect(target, "drop", G_CALLBACK(onDrop), y);
    gtk_widget_add_controller(y->drop, GTK_EVENT_CONTROLLER(target));

    // Seed and key.
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    GtkWidget *seedLabel = gtk_label_new_with_mnemonic("_Seed");
    GtkWidget *keyLabel = gtk_label_new_with_mnemonic("_Key");
    gtk_widget_set_halign(seedLabel, GTK_ALIGN_END);
    gtk_widget_set_halign(keyLabel, GTK_ALIGN_END);
    y->seed = field("A whole number", y);
    y->key = field("Like 987.1.242", y);
    gtk_label_set_mnemonic_widget(GTK_LABEL(seedLabel), y->seed);
    gtk_label_set_mnemonic_widget(GTK_LABEL(keyLabel), y->key);
    gtk_accessible_update_relation(GTK_ACCESSIBLE(y->seed), GTK_ACCESSIBLE_RELATION_LABELLED_BY, seedLabel, NULL, -1);
    gtk_accessible_update_relation(GTK_ACCESSIBLE(y->key), GTK_ACCESSIBLE_RELATION_LABELLED_BY, keyLabel, NULL, -1);
    gtk_grid_attach(GTK_GRID(grid), seedLabel, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), y->seed, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), keyLabel, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), y->key, 1, 1, 1, 1);
    gtk_box_append(GTK_BOX(page), grid);

    // Encrypt and Decrypt.
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(actions), TRUE);
    y->encrypt = gtk_button_new_with_mnemonic("_Encrypt");
    y->decrypt = gtk_button_new_with_mnemonic("_Decrypt");
    g_signal_connect(y->encrypt, "clicked", G_CALLBACK(onEncrypt), y);
    g_signal_connect(y->decrypt, "clicked", G_CALLBACK(onDecrypt), y);
    gtk_box_append(GTK_BOX(actions), y->encrypt);
    gtk_box_append(GTK_BOX(actions), y->decrypt);
    gtk_box_append(GTK_BOX(page), actions);

    // The progress bar and Cancel, while a job runs.
    y->progressRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    y->progress = gtk_progress_bar_new();
    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(y->progress), TRUE);
    gtk_progress_bar_set_pulse_step(GTK_PROGRESS_BAR(y->progress), 0.1);
    gtk_widget_set_hexpand(y->progress, TRUE);
    gtk_widget_set_valign(y->progress, GTK_ALIGN_CENTER);
    y->cancel = gtk_button_new_with_mnemonic("C_ancel");
    g_signal_connect(y->cancel, "clicked", G_CALLBACK(onCancel), y);
    gtk_box_append(GTK_BOX(y->progressRow), y->progress);
    gtk_box_append(GTK_BOX(y->progressRow), y->cancel);
    gtk_widget_set_visible(y->progressRow, FALSE);
    gtk_box_append(GTK_BOX(page), y->progressRow);

    // One line of news.
    y->status = gtk_label_new(" ");
    gtk_label_set_wrap(GTK_LABEL(y->status), TRUE);
    gtk_label_set_xalign(GTK_LABEL(y->status), 0);
    gtk_widget_set_hexpand(y->status, TRUE);
    gtk_accessible_update_property(GTK_ACCESSIBLE(y->status), GTK_ACCESSIBLE_PROPERTY_LABEL, "Status", -1);
    gtk_box_append(GTK_BOX(page), y->status);

    // What happens to the files.
    GtkWidget *note = gtk_label_new("The new file is saved next to the original, "
                                    "and the original is deleted once the new file is safely saved.");
    gtk_label_set_wrap(GTK_LABEL(note), TRUE);
    gtk_label_set_xalign(GTK_LABEL(note), 0);
    gtk_widget_add_css_class(note, "dim-label");
    gtk_widget_add_css_class(note, "caption");
    gtk_box_append(GTK_BOX(page), note);

    setFile(y, y->path);
    gtk_widget_grab_focus(y->path ? y->seed : y->choose);
}

static void onActivate(GtkApplication *app, Yabgu *y) {
    if (!y->window) buildWindow(app, y);
    gtk_window_present(GTK_WINDOW(y->window));
}

// "yabgu FILE", "Open With" in a file manager, or a file dropped on the
// program's icon.
static void onOpen(GtkApplication *app, GFile **files, int count, const char *hint, Yabgu *y) {
    (void)hint;
    onActivate(app, y);
    if (count > 0 && !y->running) {
        takeFile(y, files[0]);
        if (y->path) gtk_widget_grab_focus(y->seed);
    }
    if (count > 1) status(y, NOTE, "Yabgu takes one file at a time, so it took the first one.");
}

static void onShutdown(GApplication *app, Yabgu *y) {
    (void)app;
    if (y->window) clearCopied(y);
    forgetCopied(y);
    g_clear_object(&y->colors);
    g_clear_pointer(&y->path, g_free);
}

int main(int argc, char **argv) {
    static Yabgu yabgu;

#ifdef G_OS_WIN32
    // GTK's settings schemas ship next to yabgu.exe, in case any part of GTK
    // reads its settings (without them, GTK stops the program).
    char *base = g_win32_get_package_installation_directory_of_module(NULL);
    char *schemas = g_build_filename(base, "share", "glib-2.0", "schemas", NULL);
    g_setenv("GSETTINGS_SCHEMA_DIR", schemas, TRUE);
    g_free(schemas);
    g_free(base);
#endif

    GtkApplication *app = gtk_application_new(APP_ID, G_APPLICATION_NON_UNIQUE | G_APPLICATION_HANDLES_OPEN);
    static const GActionEntry actions[] = {
        {"about", onAbout, NULL, NULL, NULL, {0}},
        {"quit", onQuit, NULL, NULL, NULL, {0}},
#ifndef G_OS_WIN32
        {"install", onInstall, NULL, NULL, NULL, {0}},
        {"uninstall", onUninstall, NULL, NULL, NULL, {0}},
#endif
    };
    g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), &yabgu);
#ifndef G_OS_WIN32
    updateInstallActions();
    g_application_add_main_option(G_APPLICATION(app), "install", 0, 0, G_OPTION_ARG_NONE,
                                  "Add Yabgu to your app menu (copies it to ~/.local/bin)", NULL);
    g_application_add_main_option(G_APPLICATION(app), "uninstall", 0, 0, G_OPTION_ARG_NONE,
                                  "Remove Yabgu from your app menu again", NULL);
    g_signal_connect(app, "handle-local-options", G_CALLBACK(onLocalOptions), NULL);
#endif
    static const char *quitKeys[] = {"<Control>q", NULL};
    gtk_application_set_accels_for_action(app, "app.quit", quitKeys);
    g_signal_connect(app, "activate", G_CALLBACK(onActivate), &yabgu);
    g_signal_connect(app, "open", G_CALLBACK(onOpen), &yabgu);
    g_signal_connect(app, "shutdown", G_CALLBACK(onShutdown), &yabgu);
    int rc = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return rc;
}
