/*
 * os_report - machine-readable output for the desktop dashboard (the "window").
 *
 * When the dashboard connects it types `telemetry on`. From then on the OS ALSO prints
 * special lines that start with '@' followed by a tag letter and a JSON object, e.g.
 *     @T{"t":42,...}     system snapshot (once per second)
 *     @E{"id":"TASK_STALL",...}   one OS event
 *     @R{"lab":"race",...}        result of a lab experiment
 *     @G{...}                     timeline (Gantt chart) of the scheduler lab
 * The dashboard hides these lines from its terminal pane and draws them as graphics.
 * When telemetry is off (the normal state) NOTHING extra is printed, so a plain serial
 * monitor stays clean and readable.
 */
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void os_report_enable(bool on);
bool os_report_enabled(void);
/* Prints "@<tag><json>\n" if enabled. `json` must be one line, no newline. */
void os_report_emit(char tag, const char *json);

#ifdef __cplusplus
}
#endif
