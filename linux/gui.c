/*
 * Rufus for Linux - GTK 4 front end.
 * It runs unprivileged: all disk work, and all safety checks, are done by
 * rufus-cli, which is started through pkexec.
 *
 * Copyright © 2026 gokalpcelik
 * License: GPL v3 or later (see ../LICENSE.txt)
 */
#include <gtk/gtk.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { MODE_ISO, MODE_RAW, MODE_FORMAT, MODE_FREEDOS };

static const char* const mode_names[] = { "Create a bootable drive from an ISO",
	"Write a disk image as is", "Format only", "Create a FreeDOS drive (BIOS boot)", NULL };
static const char* const scheme_names[] = { "MBR", "GPT", NULL };
static const char* const iso_fs_names[] = { "Automatic", "FAT32", "NTFS", NULL };
static const char* const format_fs_names[] = { "FAT32", "NTFS", "exFAT", "ext4", "ext3", "ext2", NULL };

typedef struct {
	char name[64];
	char model[128];
	guint64 size, diskseq;
} drive_t;

static struct {
	GtkWindow* window;
	GtkDropDown *device, *mode, *scheme, *fs;
	GtkWidget *image_button, *label, *uefi_only, *verify, *start, *cancel, *refresh, *options;
	GtkWidget *image_row, *scheme_row, *fs_row, *label_row;
	GtkProgressBar* bar;
	GtkLabel* status;
	GtkTextView* log;
	GArray* drives;
	char* image;
	char* last_error;
	GSubprocess* proc;
} ui;

/* Set by tests only: offer this image file as the target, and run without pkexec */
static const char* test_image_target;

static char* cli_path(void)
{
	char self[PATH_MAX];
	ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);

	if (n <= 0)
		return g_strdup("rufus-cli");
	self[n] = 0;
	/* Next to this program, so that PATH can't substitute something else */
	char* dir = g_path_get_dirname(self);
	char* path = g_build_filename(dir, "rufus-cli", NULL);
	g_free(dir);
	return path;
}

static gboolean running(void)
{
	return ui.proc != NULL;
}

static void update_sensitivity(void)
{
	guint mode = gtk_drop_down_get_selected(ui.mode);
	gboolean idle = !running();
	gboolean have_drive = ui.drives->len > 0;
	gboolean have_image = (mode != MODE_ISO && mode != MODE_RAW) || ui.image != NULL;

	gtk_widget_set_sensitive(ui.options, idle);
	gtk_widget_set_sensitive(ui.start, idle && have_drive && have_image);
	gtk_widget_set_sensitive(ui.cancel, !idle);
}

static void mode_changed(GObject* object, GParamSpec* spec, gpointer data)
{
	guint mode = gtk_drop_down_get_selected(ui.mode);
	const char* const* fs = mode == MODE_FORMAT ? format_fs_names : iso_fs_names;

	(void)object; (void)spec; (void)data;
	GtkStringList* model = gtk_string_list_new(fs);
	gtk_drop_down_set_model(ui.fs, G_LIST_MODEL(model));
	g_object_unref(model);
	gtk_widget_set_visible(ui.image_row, mode == MODE_ISO || mode == MODE_RAW);
	gtk_widget_set_visible(ui.scheme_row, mode == MODE_ISO || mode == MODE_FORMAT);
	gtk_widget_set_visible(ui.fs_row, mode == MODE_ISO || mode == MODE_FORMAT);
	gtk_widget_set_visible(ui.label_row, mode != MODE_RAW);
	gtk_widget_set_visible(ui.uefi_only, mode == MODE_ISO);
	gtk_widget_set_visible(ui.verify, mode == MODE_RAW);
	update_sensitivity();
}

/* ----------------------------------------------------------------- drives */

static char* list_output(void)
{
	char* cli = cli_path();
	char* out = NULL;
	const char* argv[] = { cli, "list", "--porcelain", NULL };
	GSubprocess* p = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE, NULL);

	if (p != NULL) {
		g_subprocess_communicate_utf8(p, NULL, NULL, &out, NULL, NULL);
		g_object_unref(p);
	}
	g_free(cli);
	return out;
}

/* Re-read the drive list, keeping the current selection if the drive is still there */
static void refresh_drives(void)
{
	static char* previous;
	char* out = test_image_target ? g_strdup("test\t1073741824\t0\tImage file\n") : list_output();
	guint64 selected_seq = 0;
	guint selected = gtk_drop_down_get_selected(ui.device);

	if (out == NULL) {
		gtk_label_set_text(ui.status, "Cannot run rufus-cli (build it with 'make')");
		return;
	}
	if (g_strcmp0(out, previous) == 0) {
		g_free(out);
		return;
	}
	if (selected < ui.drives->len)
		selected_seq = g_array_index(ui.drives, drive_t, selected).diskseq;
	g_array_set_size(ui.drives, 0);

	GtkStringList* model = gtk_string_list_new(NULL);
	char** lines = g_strsplit(out, "\n", -1);
	guint keep = 0;
	for (int i = 0; lines[i] != NULL; i++) {
		char** field = g_strsplit(lines[i], "\t", 4);
		if (g_strv_length(field) == 4) {
			drive_t d = { .size = g_ascii_strtoull(field[1], NULL, 10),
				.diskseq = g_ascii_strtoull(field[2], NULL, 10) };
			g_strlcpy(d.name, field[0], sizeof(d.name));
			g_strlcpy(d.model, field[3], sizeof(d.model));
			char* size = g_format_size(d.size);
			char* text = g_strdup_printf("%s  (%s, /dev/%s)", d.model, size, d.name);
			gtk_string_list_append(model, text);
			if (d.diskseq == selected_seq)
				keep = ui.drives->len;
			g_array_append_val(ui.drives, d);
			g_free(text);
			g_free(size);
		}
		g_strfreev(field);
	}
	g_strfreev(lines);
	gtk_drop_down_set_model(ui.device, G_LIST_MODEL(model));
	if (ui.drives->len > 0)
		gtk_drop_down_set_selected(ui.device, keep);
	g_object_unref(model);
	g_free(previous);
	previous = out;
	gtk_label_set_text(ui.status, ui.drives->len ? "Ready" : "Plug in a USB drive");
	update_sensitivity();
}

static gboolean poll_drives(gpointer data)
{
	(void)data;
	/* Don't replace the status of the last operation while nothing changes */
	if (!running())
		refresh_drives();
	return G_SOURCE_CONTINUE;
}

/* ------------------------------------------------------------------ image */

static void set_image(const char* path)
{
	g_free(ui.image);
	ui.image = g_strdup(path);
	char* name = g_path_get_basename(path);
	gtk_button_set_label(GTK_BUTTON(ui.image_button), name);
	gtk_widget_set_tooltip_text(ui.image_button, path);
	g_free(name);
	update_sensitivity();
}

static void image_chosen(GObject* source, GAsyncResult* result, gpointer data)
{
	GFile* file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, NULL);

	(void)data;
	if (file == NULL)
		return;
	const char* path = g_file_peek_path(file);
	if (path != NULL)
		set_image(path);
	else
		gtk_label_set_text(ui.status, "Only local files can be used");
	g_object_unref(file);
}

static void choose_image(GtkButton* button, gpointer data)
{
	static const char* const suffixes[] = { "iso", "img", "raw", "bin", NULL };
	GtkFileDialog* dialog = gtk_file_dialog_new();
	GtkFileFilter* images = gtk_file_filter_new(), *all = gtk_file_filter_new();
	GListStore* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);

	(void)button; (void)data;
	gtk_file_filter_set_name(images, "Disk images");
	for (int i = 0; suffixes[i] != NULL; i++)
		gtk_file_filter_add_suffix(images, suffixes[i]);
	gtk_file_filter_set_name(all, "All files");
	gtk_file_filter_add_pattern(all, "*");
	g_list_store_append(filters, images);
	g_list_store_append(filters, all);
	gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
	gtk_file_dialog_open(dialog, ui.window, NULL, image_chosen, NULL);
	g_object_unref(images);
	g_object_unref(all);
	g_object_unref(filters);
	g_object_unref(dialog);
}

/* -------------------------------------------------------------- operation */

static void log_line(const char* line)
{
	GtkTextBuffer* buffer = gtk_text_view_get_buffer(ui.log);
	GtkTextIter end;

	gtk_text_buffer_get_end_iter(buffer, &end);
	gtk_text_buffer_insert(buffer, &end, line, -1);
	gtk_text_buffer_insert(buffer, &end, "\n", -1);
	gtk_text_buffer_get_end_iter(buffer, &end);
	gtk_text_view_scroll_to_iter(ui.log, &end, 0, FALSE, 0, 0);
}

static void handle_line(const char* line)
{
	if (g_str_has_prefix(line, "@PROGRESS ")) {
		char* what;
		long pct = strtol(line + 10, &what, 10);
		gtk_progress_bar_set_fraction(ui.bar, CLAMP(pct, 0, 100) / 100.0);
		gtk_label_set_text(ui.status, what + (*what == ' '));
		return;
	}
	log_line(line);
	if (g_str_has_prefix(line, "error: ")) {
		g_free(ui.last_error);
		ui.last_error = g_strdup(line + 7);
	} else if (!g_str_has_prefix(line, "warning: ")) {
		gtk_label_set_text(ui.status, line);
	}
}

static void finished(GObject* source, GAsyncResult* result, gpointer data)
{
	GSubprocess* p = G_SUBPROCESS(source);
	int status = -1;

	(void)data;
	if (g_subprocess_wait_finish(p, result, NULL) && g_subprocess_get_if_exited(p))
		status = g_subprocess_get_exit_status(p);
	g_clear_object(&ui.proc);

	if (status == 0) {
		gtk_progress_bar_set_fraction(ui.bar, 1.0);
		gtk_label_set_text(ui.status, "Done. It is safe to remove the drive.");
	} else {
		gtk_progress_bar_set_fraction(ui.bar, 0.0);
		/* pkexec: 126 when the password dialog is dismissed, 127 when not authorised */
		const char* why = ui.last_error ? ui.last_error :
			(status == 126 || status == 127) ? "authorisation was not given" : "see the log";
		char* text = g_strdup_printf("Failed: %s", why);
		gtk_label_set_text(ui.status, text);
		g_free(text);
	}
	update_sensitivity();
}

static void read_line(GObject* source, GAsyncResult* result, gpointer data)
{
	GDataInputStream* stream = G_DATA_INPUT_STREAM(source);
	char* line = g_data_input_stream_read_line_finish(stream, result, NULL, NULL);

	if (line == NULL) {
		/* End of output: now collect the exit status */
		g_subprocess_wait_async(G_SUBPROCESS(data), NULL, finished, NULL);
		g_object_unref(stream);
		g_object_unref(data);
		return;
	}
	char* text = g_utf8_make_valid(line, -1);
	handle_line(text);
	g_free(text);
	g_free(line);
	g_data_input_stream_read_line_async(stream, G_PRIORITY_DEFAULT, NULL, read_line, data);
}

static GPtrArray* build_command(const drive_t* d)
{
	guint mode = gtk_drop_down_get_selected(ui.mode);
	guint fs = gtk_drop_down_get_selected(ui.fs);
	const char* label = gtk_editable_get_text(GTK_EDITABLE(ui.label));
	GPtrArray* argv = g_ptr_array_new_with_free_func(g_free);
#define ADD(s) g_ptr_array_add(argv, g_strdup(s))

	if (!test_image_target)
		ADD("pkexec");
	g_ptr_array_add(argv, cli_path());
	ADD(mode == MODE_ISO ? "create" : mode == MODE_RAW ? "write" : mode == MODE_FREEDOS ? "freedos" : "format");
	if (test_image_target) {
		ADD(test_image_target);
		ADD("--image");
	} else {
		g_ptr_array_add(argv, g_strdup_printf("/dev/%s", d->name));
		ADD("--diskseq");
		g_ptr_array_add(argv, g_strdup_printf("%" G_GUINT64_FORMAT, d->diskseq));
		/* Desktops mount USB drives on their own; the dialog has warned about this */
		ADD("--unmount");
	}
	if (mode == MODE_ISO || mode == MODE_RAW)
		ADD(ui.image);
	if (mode == MODE_FREEDOS && label[0] != 0)
		g_ptr_array_add(argv, g_strdup_printf("--label=%s", label));
	if (mode == MODE_ISO || mode == MODE_FORMAT) {
		ADD("--scheme");
		ADD(gtk_drop_down_get_selected(ui.scheme) == 1 ? "gpt" : "mbr");
		if (mode == MODE_FORMAT || fs != 0) {
			char* name = g_ascii_strdown((mode == MODE_FORMAT ? format_fs_names : iso_fs_names)[fs], -1);
			ADD("--fs");
			g_ptr_array_add(argv, name);
		}
		if (label[0] != 0) {
			g_ptr_array_add(argv, g_strdup_printf("--label=%s", label));
		}
	}
	if (mode == MODE_ISO && gtk_check_button_get_active(GTK_CHECK_BUTTON(ui.uefi_only)))
		ADD("--uefi-only");
	if (mode == MODE_RAW && !gtk_check_button_get_active(GTK_CHECK_BUTTON(ui.verify)))
		ADD("--no-verify");
	ADD("--yes");
	ADD("--front-end");
#undef ADD
	g_ptr_array_add(argv, NULL);
	return argv;
}

static void run_operation(const drive_t* d)
{
	GPtrArray* argv = build_command(d);
	GError* error = NULL;

	g_clear_pointer(&ui.last_error, g_free);
	gtk_text_buffer_set_text(gtk_text_view_get_buffer(ui.log), "", 0);
	gtk_progress_bar_set_fraction(ui.bar, 0.0);
	ui.proc = g_subprocess_newv((const char* const*)argv->pdata, G_SUBPROCESS_FLAGS_STDIN_PIPE |
		G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE, &error);
	g_ptr_array_unref(argv);
	if (ui.proc == NULL) {
		gtk_label_set_text(ui.status, error->message);
		g_error_free(error);
		return;
	}
	gtk_label_set_text(ui.status, "Starting");
	update_sensitivity();
	GDataInputStream* out = g_data_input_stream_new(g_subprocess_get_stdout_pipe(ui.proc));
	g_data_input_stream_read_line_async(out, G_PRIORITY_DEFAULT, NULL, read_line, g_object_ref(ui.proc));
}

static void confirmed(GObject* source, GAsyncResult* result, gpointer data)
{
	drive_t* d = data;

	if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL) == 1 && !running())
		run_operation(d);
	g_free(d);
}

static void start_clicked(GtkButton* button, gpointer data)
{
	static const char* const buttons[] = { "Cancel", "Erase and continue", NULL };
	guint selected = gtk_drop_down_get_selected(ui.device);

	(void)button; (void)data;
	if (selected >= ui.drives->len)
		return;
	/* A copy: the list can change while the dialog is open */
	drive_t* d = g_memdup2(&g_array_index(ui.drives, drive_t, selected), sizeof(drive_t));
	char* size = g_format_size(d->size);
	GtkAlertDialog* dialog = gtk_alert_dialog_new("Erase /dev/%s?", d->name);
	char* detail = g_strdup_printf("%s (%s)\n\nAll data on this drive will be destroyed. "
		"Its mounted partitions will be unmounted.", d->model, size);
	gtk_alert_dialog_set_detail(dialog, detail);
	gtk_alert_dialog_set_buttons(dialog, buttons);
	gtk_alert_dialog_set_cancel_button(dialog, 0);
	gtk_alert_dialog_set_default_button(dialog, 0);
	gtk_alert_dialog_choose(dialog, ui.window, NULL, confirmed, d);
	g_object_unref(dialog);
	g_free(detail);
	g_free(size);
}

/* rufus-cli runs as root and can't be signalled: closing its stdin asks it to stop */
static void cancel_clicked(GtkButton* button, gpointer data)
{
	(void)button; (void)data;
	if (!running())
		return;
	g_output_stream_close(g_subprocess_get_stdin_pipe(ui.proc), NULL, NULL);
	gtk_label_set_text(ui.status, "Cancelling (some steps have to finish first)");
	gtk_widget_set_sensitive(ui.cancel, FALSE);
}

static gboolean close_requested(GtkWindow* window, gpointer data)
{
	(void)window; (void)data;
	if (!running())
		return FALSE;
	gtk_label_set_text(ui.status, "An operation is running: cancel it before closing");
	return TRUE;
}

/* ----------------------------------------------------------------- window */

static GtkWidget* row(GtkWidget* box, const char* title, GtkWidget* widget)
{
	GtkWidget* r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget* l = gtk_label_new(title);

	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_widget_set_size_request(l, 120, -1);
	gtk_widget_set_hexpand(widget, TRUE);
	gtk_box_append(GTK_BOX(r), l);
	gtk_box_append(GTK_BOX(r), widget);
	gtk_box_append(GTK_BOX(box), r);
	return r;
}

static void activate(GtkApplication* app, gpointer data)
{
	(void)data;
	ui.drives = g_array_new(FALSE, FALSE, sizeof(drive_t));
	ui.window = GTK_WINDOW(gtk_application_window_new(app));
	gtk_window_set_title(ui.window, "Rufus for Linux");
	gtk_window_set_default_size(ui.window, 560, -1);
	g_signal_connect(ui.window, "close-request", G_CALLBACK(close_requested), NULL);

	GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_widget_set_margin_top(box, 16);
	gtk_widget_set_margin_bottom(box, 16);
	gtk_widget_set_margin_start(box, 16);
	gtk_widget_set_margin_end(box, 16);
	gtk_window_set_child(ui.window, box);

	ui.options = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_box_append(GTK_BOX(box), ui.options);

	GtkWidget* drive_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	ui.device = GTK_DROP_DOWN(gtk_drop_down_new(NULL, NULL));
	gtk_widget_set_hexpand(GTK_WIDGET(ui.device), TRUE);
	ui.refresh = gtk_button_new_from_icon_name("view-refresh-symbolic");
	gtk_widget_set_tooltip_text(ui.refresh, "Look for drives again");
	g_signal_connect_swapped(ui.refresh, "clicked", G_CALLBACK(refresh_drives), NULL);
	gtk_box_append(GTK_BOX(drive_box), GTK_WIDGET(ui.device));
	gtk_box_append(GTK_BOX(drive_box), ui.refresh);
	row(ui.options, "Drive", drive_box);

	ui.mode = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(mode_names));
	row(ui.options, "Action", GTK_WIDGET(ui.mode));
	ui.image_button = gtk_button_new_with_label("Choose a file…");
	gtk_label_set_ellipsize(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(ui.image_button))), PANGO_ELLIPSIZE_MIDDLE);
	g_signal_connect(ui.image_button, "clicked", G_CALLBACK(choose_image), NULL);
	ui.image_row = row(ui.options, "Image", ui.image_button);
	ui.scheme = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(scheme_names));
	ui.scheme_row = row(ui.options, "Partition table", GTK_WIDGET(ui.scheme));
	ui.fs = GTK_DROP_DOWN(gtk_drop_down_new(NULL, NULL));
	ui.fs_row = row(ui.options, "File system", GTK_WIDGET(ui.fs));
	ui.label = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(ui.label), "Volume label (optional)");
	gtk_entry_set_max_length(GTK_ENTRY(ui.label), 32);
	ui.label_row = row(ui.options, "Label", ui.label);
	ui.uefi_only = gtk_check_button_new_with_label("UEFI only (no BIOS boot)");
	gtk_box_append(GTK_BOX(ui.options), ui.uefi_only);
	ui.verify = gtk_check_button_new_with_label("Verify after writing");
	gtk_check_button_set_active(GTK_CHECK_BUTTON(ui.verify), TRUE);
	gtk_box_append(GTK_BOX(ui.options), ui.verify);

	ui.bar = GTK_PROGRESS_BAR(gtk_progress_bar_new());
	gtk_progress_bar_set_show_text(ui.bar, TRUE);
	gtk_box_append(GTK_BOX(box), GTK_WIDGET(ui.bar));
	ui.status = GTK_LABEL(gtk_label_new(""));
	gtk_label_set_xalign(ui.status, 0);
	gtk_label_set_wrap(ui.status, TRUE);
	gtk_label_set_max_width_chars(ui.status, 60);
	gtk_box_append(GTK_BOX(box), GTK_WIDGET(ui.status));

	ui.log = GTK_TEXT_VIEW(gtk_text_view_new());
	gtk_text_view_set_editable(ui.log, FALSE);
	gtk_text_view_set_monospace(ui.log, TRUE);
	gtk_text_view_set_wrap_mode(ui.log, GTK_WRAP_WORD_CHAR);
	GtkWidget* scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(ui.log));
	gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 160);
	gtk_widget_set_vexpand(scroll, TRUE);
	GtkWidget* expander = gtk_expander_new("Log");
	gtk_expander_set_child(GTK_EXPANDER(expander), scroll);
	gtk_box_append(GTK_BOX(box), expander);

	GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_halign(buttons, GTK_ALIGN_END);
	ui.cancel = gtk_button_new_with_label("Cancel");
	g_signal_connect(ui.cancel, "clicked", G_CALLBACK(cancel_clicked), NULL);
	ui.start = gtk_button_new_with_label("Start");
	gtk_widget_add_css_class(ui.start, "suggested-action");
	g_signal_connect(ui.start, "clicked", G_CALLBACK(start_clicked), NULL);
	gtk_box_append(GTK_BOX(buttons), ui.cancel);
	gtk_box_append(GTK_BOX(buttons), ui.start);
	gtk_box_append(GTK_BOX(box), buttons);

	g_signal_connect(ui.mode, "notify::selected", G_CALLBACK(mode_changed), NULL);
	mode_changed(NULL, NULL, NULL);
	refresh_drives();
	g_timeout_add_seconds(2, poll_drives, NULL);
	gtk_window_present(ui.window);
}

int main(int argc, char** argv)
{
	GtkApplication* app = gtk_application_new("io.github.gokalpcelik.RufusLinux", G_APPLICATION_NON_UNIQUE);
	int r;

	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	r = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return r;
}
