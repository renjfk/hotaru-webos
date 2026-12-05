/* log.h - the app's single logging facility.
 *
 * Everything goes to LOG_PATH (there is no journald on the TV; read it over
 * SSH), every line prefixed with the local time ("HH:MM:SS.mmm "). Each launch
 * starts a new file and keeps the previous one as LOG_PATH ".1": a run that
 * crashed is read after the app is opened again. Entry points:
 *   log_msg()   lifecycle/diagnostic lines, file only ("display ... ready").
 *   log_event() user-visible events, written as "ui: [TAG] msg" and forwarded
 *               to the registered sink (the on-screen Log panel).
 *   log_probe() diagnostics for checking the hardware on the TV, written as
 *               "probe: msg" only while probe mode is on (log_set_probe).
 * Any thread may log. The sink is only ever called on the main thread: events
 * logged elsewhere (libchiaki, PSN workers) wait for log_pump(), which the
 * main loop calls every iteration.
 */
#ifndef HOTARU_LOG_H
#define HOTARU_LOG_H

#include <stdbool.h>

#define LOG_PATH "/tmp/hotaru.log"

typedef enum { LOG_INFO, LOG_OK, LOG_WARN, LOG_ERR } log_level_t;

/* receives every log_event(); tag is without brackets, msg has no '#' */
typedef void (*log_sink_t)(log_level_t level, const char *tag, const char *msg);

void log_init(const char *path); /* on the main thread; keeps the last run's file first (log_keep_previous) */
/* rename a regular file at path to path ".1", replacing an older one: best effort, and nothing else
 * (a symlink such as /dev/stdout, a device or a missing file) is touched */
void log_keep_previous(const char *path);
void log_close(void);
void log_set_sink(log_sink_t sink);
void log_pump(void); /* main thread: hand events from other threads to the sink */

void log_msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_event(log_level_t level, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/* probe mode: raw input, discovery answers, the network and the frame timing, for the checks
 * that only the TV can answer (docs/TV-CHECKS.md) */
void log_set_probe(bool on);
bool log_probe_on(void);
void log_probe(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
