#ifndef PS4_LOG_H
#define PS4_LOG_H

// Asynchronous stdout/stderr (see ps4_log.c). Restores direct writes and waits until everything
// written so far has reached the original files. Async-signal-safe; safe to call repeatedly and
// from several threads.
void ps4_log_drain_sync(double timeout_s);

// Sends what is written after a drain (a crash report, the last lines before exit) to the file
// at path, truncated, instead of the original targets. For Android, where those are /dev/null.
// Returns 0 on success, -1 with errno set.
int ps4_log_set_exit_file(const char *path);

#endif
