#ifndef APP_UI_EVENTS_H
#define APP_UI_EVENTS_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void app_ui_events_init(void);
void app_ui_events_set_home_active(bool active);

#ifdef __cplusplus
}
#endif

#endif
