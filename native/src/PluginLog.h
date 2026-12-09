#pragma once

#include "UzcvInternal.h"

void SetPluginLogCallback(uzcv_log_callback_t callback);
void LogMessage(uzcv_log_level_t level, const char* fmt, ...);
