#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t web_server_start(void);
void web_server_broadcast_ws(const char *type, const char *json_data);

#ifdef __cplusplus
}
#endif
