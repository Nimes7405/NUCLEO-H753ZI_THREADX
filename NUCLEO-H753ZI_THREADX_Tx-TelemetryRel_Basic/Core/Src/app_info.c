#include "app_info.h"
#include "app_console.h"

#ifndef APP_FW_NAME
#define APP_FW_NAME "Tx-TelemetryRel_Basic"
#endif
#ifndef APP_FW_VERSION
#define APP_FW_VERSION "P4"
#endif
#ifndef APP_FW_GIT
#define APP_FW_GIT "unknown"
#endif
#ifndef APP_FW_BUILD
#define APP_FW_BUILD "unknown"
#endif
#ifndef APP_FW_OPT
#define APP_FW_OPT "unknown"
#endif

const char *app_info_name(void)    { return APP_FW_NAME; }
const char *app_info_version(void) { return APP_FW_VERSION; }
const char *app_info_git(void)     { return APP_FW_GIT; }
const char *app_info_build(void)   { return APP_FW_BUILD; }
const char *app_info_opt(void)     { return APP_FW_OPT; }

void app_info_report(void)
{
  con_printf("fw: %s %s git=%s build=%s opt=%s\r\n",
             app_info_name(), app_info_version(), app_info_git(),
             app_info_build(), app_info_opt());
}
