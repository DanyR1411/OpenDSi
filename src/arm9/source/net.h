// FastDSi Wi-Fi debug link. Clean-room code.
#ifndef FDSI_NET_H
#define FDSI_NET_H

#include <stdbool.h>

typedef void (*net_run_cb_t)(const char *path);

void net_start(net_run_cb_t run_cb);
void net_poll(void);
void net_close(void);
void net_shutdown(void);
bool net_linked(void);
const char *net_status(void);

#endif
