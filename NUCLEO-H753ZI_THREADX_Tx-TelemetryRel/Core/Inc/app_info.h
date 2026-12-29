#ifndef APP_INFO_H
#define APP_INFO_H

/* Firmware identity: name, stage, git hash (+dirty), UTC build date, -O level.
   The values come from the Makefile so `ver` reports the exact image running. */
const char *app_info_name(void);
const char *app_info_version(void);
const char *app_info_git(void);
const char *app_info_build(void);
const char *app_info_opt(void);
void app_info_report(void);

#endif
