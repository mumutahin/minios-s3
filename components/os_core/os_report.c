#include "os_report.h"

#include <stdio.h>

static volatile bool s_on;

void os_report_enable(bool on) { s_on = on; }
bool os_report_enabled(void)   { return s_on; }

void os_report_emit(char tag, const char *json)
{
    if (!s_on || !json) {
        return;
    }
    /* A single printf per line keeps lines from different tasks from mixing mid-line. */
    printf("@%c%s\n", tag, json);
}
