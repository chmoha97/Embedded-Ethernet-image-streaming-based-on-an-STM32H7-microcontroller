#ifndef NET_WEB_IF_H
#define NET_WEB_IF_H

#ifdef __cplusplus
extern "C" {
#endif

#include "lwip/netif.h"
#include "lwip/ip4_addr.h"

typedef enum {
  NET_MODE_DHCP = 0,
  NET_MODE_STATIC
} net_mode_t;

typedef enum {
  CAM_RES_2K = 0,
  CAM_RES_1080,
  CAM_RES_720,
  CAM_RES_480
} cam_resolution_t;

typedef enum {
  CAM_FPS_1 = 0,
  CAM_FPS_3,
  CAM_FPS_5,
  CAM_FPS_10,
  CAM_FPS_15
} cam_fps_t;

typedef struct {
  net_mode_t mode;
  ip4_addr_t ip;
  ip4_addr_t netmask;
  ip4_addr_t gw;
  cam_resolution_t resolution;
  cam_fps_t fps;
} net_config_t;


void net_web_init(struct netif *netif);
void net_web_poll(struct netif *netif);
void net_set_mode(struct netif *netif, net_mode_t new_mode);
const net_config_t *net_get_config(void);

#ifdef __cplusplus
}
#endif

#endif
