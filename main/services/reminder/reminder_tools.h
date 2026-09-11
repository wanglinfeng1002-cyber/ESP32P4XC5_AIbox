#pragma once
#include "cJSON.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    const char *name;
    const char *description;
    const char *schema;
    char *(*call)(const cJSON *args);
} xz_reminder_tool_t;
const xz_reminder_tool_t *xz_reminder_tools(int *count);
void xiaozhi_reminder_set_notify(void);
int xiaozhi_reminder_announcing(void);
int xiaozhi_reminder_get_due(char *text, int text_size);
#ifdef __cplusplus
}
#endif
