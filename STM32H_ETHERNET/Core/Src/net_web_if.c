/*
 * net_web_if.c
 *
 * Phase 1 HTTP configuration interface.
 * This module:
 *  - stores the current user settings,
 *  - serves the web configuration page,
 *  - handles network and camera setting updates,
 *  - applies DHCP or static IPv4 configuration through lwIP.
 *
 * In Phase 1, resolution and frame-rate settings are local configuration only.
 */
#include "net_web_if.h"
#include "lwip/dhcp.h"
#include "lwip/tcp.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include "main.h"
#include "lwip/ip4_addr.h"

/* Current user configuration used by the web page and network control logic. */
static net_config_t net_cfg;

static struct tcp_pcb *http_pcb = NULL;
static struct netif *http_netif = NULL;
static uint8_t pending_mode_change = 0;
#define HTTP_PAGE_BUF_SIZE 2048
static net_mode_t requested_mode = NET_MODE_DHCP;

static err_t http_accept(void *arg, struct tcp_pcb *newpcb, err_t err);
static err_t http_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err);
static void http_server_init(void);
static int http_get_param(const char *req, const char *key, char *out, size_t out_len);
static int parse_ipv4_param(const char *req, const char *key, ip4_addr_t *addr);
static int camera_get_resolution(const char *req, cam_resolution_t *res);
static int camera_get_fps(const char *req, cam_fps_t *fps);
static const char *cam_resolution_to_string(cam_resolution_t res);
static const char *cam_fps_to_string(cam_fps_t fps);

/* Shared HTTP transmit buffer for the generated web page. */
static char http_tx_buf[HTTP_PAGE_BUF_SIZE];
static u16_t http_tx_len = 0;
static u16_t http_tx_off = 0;

/* Print the current IPv4 network configuration to the debug UART. */
static void net_debug_print_config(struct netif *netif)
{
  char ip_buf[16];
  char mask_buf[16];
  char gw_buf[16];

  ip4addr_ntoa_r(netif_ip4_addr(netif),    ip_buf,  sizeof(ip_buf));
  ip4addr_ntoa_r(netif_ip4_netmask(netif), mask_buf, sizeof(mask_buf));
  ip4addr_ntoa_r(netif_ip4_gw(netif),      gw_buf,  sizeof(gw_buf));

  printf("NET: mode=%s IP=%s MASK=%s GW=%s\r\n",
         (net_cfg.mode == NET_MODE_DHCP) ? "DHCP" : "STATIC",
         ip_buf, mask_buf, gw_buf);
}

/* Apply the static IPv4 configuration currently stored in net_cfg. */
static void net_apply_static(struct netif *netif)
{
#if LWIP_DHCP
  dhcp_stop(netif);
#endif

  netif_set_down(netif);
  netif_set_addr(netif, &net_cfg.ip, &net_cfg.netmask, &net_cfg.gw);

  if (netif_is_link_up(netif)) {
    netif_set_up(netif);
  }
}

/* Switch the interface back to DHCP mode and clear the previous IPv4 address. */
static void net_apply_dhcp(struct netif *netif)
{
  ip4_addr_t zero = IPADDR4_INIT_BYTES(0,0,0,0);

#if LWIP_DHCP
  dhcp_stop(netif);
#endif

  netif_set_down(netif);
  netif_set_addr(netif, &zero, &zero, &zero);

  if (netif_is_link_up(netif)) {
    netif_set_up(netif);
#if LWIP_DHCP
    dhcp_start(netif);
#endif
    printf("NET: DHCP start requested\r\n");
  } else {
    printf("NET: link down, DHCP not started\r\n");
  }
}

/* Initialize default Phase 1 configuration and start the HTTP server. */
void net_web_init(struct netif *netif)
{
  http_netif = netif;
  /* Default boot configuration for the demonstrator. */
  net_cfg.mode = NET_MODE_DHCP;
  net_cfg.resolution = CAM_RES_1080;
  net_cfg.fps        = CAM_FPS_5;
  IP4_ADDR(&net_cfg.ip,      192,168,10,2);
  IP4_ADDR(&net_cfg.netmask, 255,255,255,0);
  IP4_ADDR(&net_cfg.gw,      192,168,10,1);

  if (net_cfg.mode == NET_MODE_STATIC) {
    net_apply_static(netif);
  } else {
    net_apply_dhcp(netif);
  }

  http_server_init();
}

/* Change network mode and apply it immediately. */
void net_set_mode(struct netif *netif, net_mode_t new_mode)
{
  if (new_mode == net_cfg.mode) {
    return;
  }

  net_cfg.mode = new_mode;

  if (new_mode == NET_MODE_STATIC) {
    net_apply_static(netif);
  } else {
    net_apply_dhcp(netif);
  }

  net_debug_print_config(netif);
}

/* Periodic service function.
 * Applies deferred mode changes and reports DHCP address acquisition once.
*/
void net_web_poll(struct netif *netif)
{
  static uint8_t last_ip_valid = 0;
  uint8_t ip_valid = !ip4_addr_isany_val(*netif_ip4_addr(netif));

  if (pending_mode_change) {
    pending_mode_change = 0;
    printf("NET: applying pending mode change\r\n");
    net_set_mode(netif, requested_mode);
  }

  if (ip_valid && !last_ip_valid) {
    printf("DHCP: IP acquired\r\n");
    net_debug_print_config(netif);
  }

  last_ip_valid = ip_valid;
}

/* Return read-only access to the current user configuration. */
const net_config_t *net_get_config(void)
{
  return &net_cfg;
}

/* Extract one key=value parameter from a raw HTTP GET request line. */
static int http_get_param(const char *req, const char *key, char *out, size_t out_len)
{
  const char *p;
  size_t key_len = strlen(key);
  size_t i = 0;

  p = strstr(req, key);
  if (p == NULL) {
    return 0;
  }

  p += key_len;

  while (*p && *p != '&' && *p != ' ' && *p != '\r' && *p != '\n') {
    if (i < (out_len - 1)) {
      out[i++] = *p;
    }
    p++;
  }

  out[i] = '\0';
  return 1;
}

/* Parse one IPv4 parameter from the HTTP request. */
static int parse_ipv4_param(const char *req, const char *key, ip4_addr_t *addr)
{
  char buf[20];

  if (!http_get_param(req, key, buf, sizeof(buf))) {
    return 0;
  }

  return ip4addr_aton(buf, addr);
}

/* Convert the "res" query parameter into the internal resolution enum. */
static int camera_get_resolution(const char *req, cam_resolution_t *res)
{
  char buf[16];

  if (!http_get_param(req, "res=", buf, sizeof(buf))) {
    return 0;
  }

  if (strcmp(buf, "2k") == 0) {
    *res = CAM_RES_2K;
  } else if (strcmp(buf, "1080") == 0) {
    *res = CAM_RES_1080;
  } else if (strcmp(buf, "720") == 0) {
    *res = CAM_RES_720;
  } else if (strcmp(buf, "480") == 0) {
    *res = CAM_RES_480;
  } else {
    return 0;
  }

  return 1;
}

/* Convert the "fps" query parameter into the internal FPS enum. */
static int camera_get_fps(const char *req, cam_fps_t *fps)
{
  char buf[16];

  if (!http_get_param(req, "fps=", buf, sizeof(buf))) {
    return 0;
  }

  if (strcmp(buf, "1") == 0) {
    *fps = CAM_FPS_1;
  } else if (strcmp(buf, "3") == 0) {
    *fps = CAM_FPS_3;
  } else if (strcmp(buf, "5") == 0) {
    *fps = CAM_FPS_5;
  } else if (strcmp(buf, "10") == 0) {
    *fps = CAM_FPS_10;
  } else if (strcmp(buf, "15") == 0) {
    *fps = CAM_FPS_15;
  } else {
    return 0;
  }

  return 1;
}

/* Convert internal resolution enum to a display string for the web page. */
static const char *cam_resolution_to_string(cam_resolution_t res)
{
  switch (res) {
    case CAM_RES_2K:   return "2K";
    case CAM_RES_1080: return "1080";
    case CAM_RES_720:  return "720";
    case CAM_RES_480:  return "480";
    default:           return "Unknown";
  }
}

/* Convert internal FPS enum to a display string for the web page. */
static const char *cam_fps_to_string(cam_fps_t fps)
{
  switch (fps) {
    case CAM_FPS_1:  return "1 FPS";
    case CAM_FPS_3:  return "3 FPS";
    case CAM_FPS_5:  return "5 FPS";
    case CAM_FPS_10: return "10 FPS";
    case CAM_FPS_15: return "15 FPS";
    default:         return "Unknown";
  }
}

/* Queue the generated HTTP response page into the lwIP TCP send buffer. */
static void http_try_send(struct tcp_pcb *tpcb)
{
  err_t err;
  u16_t remaining;
  u16_t snd;
  u16_t chunk;

  while (http_tx_off < http_tx_len)
  {
    remaining = (u16_t)(http_tx_len - http_tx_off);
    snd = tcp_sndbuf(tpcb);

    if (snd == 0)
    {
      break;
    }

    chunk = remaining;
    if (chunk > snd)
    {
      chunk = snd;
    }

    err = tcp_write(tpcb, &http_tx_buf[http_tx_off], chunk, TCP_WRITE_FLAG_COPY);
    if (err != ERR_OK)
    {
      printf("HTTP: tcp_write error=%d off=%u len=%u sndbuf=%u\r\n",
             err, http_tx_off, chunk, snd);
      break;
    }

//    printf("HTTP: tcp_write=0 off=%u len=%u sndbuf=%u\r\n",
//           http_tx_off, chunk, snd);

    http_tx_off = (u16_t)(http_tx_off + chunk);
  }

  tcp_output(tpcb);

//  if (http_tx_off >= http_tx_len)
//  {
//    printf("HTTP: page fully queued\r\n");
//  }
}

/* Continue sending the web page after TCP acknowledgements.
 * Once the full page is sent, close the HTTP connection.
 */
static err_t http_sent(void *arg, struct tcp_pcb *tpcb, u16_t len)
{
  LWIP_UNUSED_ARG(arg);

  //printf("HTTP: sent ack len=%u off=%u total=%u\r\n", len, http_tx_off, http_tx_len);

  if (http_tx_off < http_tx_len)
  {
    http_try_send(tpcb);
  }
  else
  {
    tcp_arg(tpcb, NULL);
    tcp_sent(tpcb, NULL);
    tcp_recv(tpcb, NULL);
    tcp_close(tpcb);
  }

  return ERR_OK;
}

/* Build and send the main configuration page.
 * The page shows current network state, current camera settings,
 * and provides simple forms to update them.
*/
static void http_send_home(struct tcp_pcb *tpcb)
{
  const net_config_t *cfg = net_get_config();
  const char *res_str = cam_resolution_to_string(cfg->resolution);
  const char *fps_str = cam_fps_to_string(cfg->fps);
  char ip_buf[16];
  char mask_buf[16];
  char gw_buf[16];
  const char *link_str;
  int n;

  printf("HTTP: show page\r\n");

  ip4addr_ntoa_r(netif_ip4_addr(http_netif), ip_buf, sizeof(ip_buf));
  ip4addr_ntoa_r(netif_ip4_netmask(http_netif), mask_buf, sizeof(mask_buf));
  ip4addr_ntoa_r(netif_ip4_gw(http_netif), gw_buf, sizeof(gw_buf));

  link_str = netif_is_link_up(http_netif) ? "UP" : "DOWN";

  n = snprintf(http_tx_buf, sizeof(http_tx_buf),
    "HTTP/1.1 200 OK\r\n"
    "Content-Type: text/html\r\n"
    "Connection: close\r\n"
    "\r\n"
    "<html><head><title>Cfg</title>"
    "<script>"
    "function updateMode(){"
    "var m=document.getElementById('mode').value;"
    "var b=document.getElementById('static_fields');"
    "if(m==='static'){b.style.display='block';}"
    "else{b.style.display='none';}"
    "}"
    "</script>"
    "</head><body onload=\"updateMode()\">"
    "<h1>Config</h1>"
    "<p>Mode:%s</p>"
    "<p>IP:%s</p>"
    "<p>Mask:%s</p>"
    "<p>GW:%s</p>"
    "<p>Link:%s</p>"
    "<p>Res:%s</p>"
    "<p>FPS:%s</p>"
    "<p>FW:1.0.0</p>"

    "<h2>Network</h2>"
    "<form method=\"GET\" action=\"/apply_network\">"
    "<p><label for=\"mode\">Mode:</label> "
    "<select name=\"mode\" id=\"mode\" onchange=\"updateMode()\">"
    "<option value=\"dhcp\" %s>DHCP</option>"
    "<option value=\"static\" %s>Static</option>"
    "</select></p>"
    "<div id=\"static_fields\" style=\"display:none;\">"
    "<p>IP:<input type=\"text\" name=\"ip\" value=\"%s\"></p>"
    "<p>Mask:<input type=\"text\" name=\"mask\" value=\"%s\"></p>"
    "<p>GW:<input type=\"text\" name=\"gw\" value=\"%s\"></p>"
    "</div>"
    "<p><button type=\"submit\">Apply</button></p>"
    "</form>"

    "<h2>Camera</h2>"
    "<form method=\"GET\" action=\"/apply_camera\">"
    "<p><label for=\"res\">Resolution:</label> "
    "<select name=\"res\" id=\"res\">"
    "<option value=\"2k\" %s>2K</option>"
    "<option value=\"1080\" %s>1080</option>"
    "<option value=\"720\" %s>720</option>"
    "<option value=\"480\" %s>480</option>"
    "</select></p>"

    "<p><label for=\"fps\">FPS:</label> "
    "<select name=\"fps\" id=\"fps\">"
    "<option value=\"1\" %s>1 FPS</option>"
    "<option value=\"3\" %s>3 FPS</option>"
    "<option value=\"5\" %s>5 FPS</option>"
    "<option value=\"10\" %s>10 FPS</option>"
    "<option value=\"15\" %s>15 FPS</option>"
    "</select></p>"
    "<p><button type=\"submit\">Apply camera</button></p>"
    "</form>"
    "</body></html>",
    (cfg->mode == NET_MODE_DHCP) ? "DHCP" : "Static",
    ip_buf, mask_buf, gw_buf,
    link_str,
    res_str, fps_str,

    (cfg->mode == NET_MODE_DHCP) ? "selected" : "",
    (cfg->mode == NET_MODE_STATIC) ? "selected" : "",
    ip_buf, mask_buf, gw_buf,

    (cfg->resolution == CAM_RES_2K)   ? "selected" : "",
    (cfg->resolution == CAM_RES_1080) ? "selected" : "",
    (cfg->resolution == CAM_RES_720)  ? "selected" : "",
    (cfg->resolution == CAM_RES_480)  ? "selected" : "",

    (cfg->fps == CAM_FPS_1)  ? "selected" : "",
    (cfg->fps == CAM_FPS_3)  ? "selected" : "",
    (cfg->fps == CAM_FPS_5)  ? "selected" : "",
    (cfg->fps == CAM_FPS_10) ? "selected" : "",
    (cfg->fps == CAM_FPS_15) ? "selected" : ""
  );

  if ((n < 0) || (n >= (int)sizeof(http_tx_buf)))
  {
    printf("HTTP: page truncated n=%d size=%u\r\n", n, (unsigned)sizeof(http_tx_buf));
    return;
  }

  http_tx_len = (u16_t)n;
  http_tx_off = 0;

  tcp_arg(tpcb, NULL);
  tcp_sent(tpcb, http_sent);

  //printf("HTTP: page len=%u\r\n", http_tx_len);

  http_try_send(tpcb);
}

/* Handle one HTTP request.
 * Supported routes:
 *   /                  -> show configuration page
 *   /apply_network?... -> switch DHCP/static and update IPv4 settings
 *   /apply_camera?...  -> update local camera demo settings
 */
static err_t http_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
  char req[256];
  uint8_t close_now = 1;

  LWIP_UNUSED_ARG(arg);
  LWIP_UNUSED_ARG(err);

  if (p == NULL) {
    tcp_close(tpcb);
    return ERR_OK;
  }

  printf("HTTP: request received\r\n");

  memset(req, 0, sizeof(req));
  pbuf_copy_partial(p, req,
                    (p->tot_len < sizeof(req) - 1) ? p->tot_len : sizeof(req) - 1,
                    0);

  if (strstr(req, "GET /apply_network?") != NULL) {
    char html[1200];

    if (strstr(req, "mode=dhcp") != NULL) {
      printf("HTTP: apply_network DHCP\r\n");

      /* Defer actual network mode change to the poll function. */
      requested_mode = NET_MODE_DHCP;
      pending_mode_change = 1;

      snprintf(html, sizeof(html),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html\r\n\r\n"
        "<html><head><title>DHCP requested</title></head><body>"
        "<h1>Network mode change requested: DHCP</h1>"
        "<p>The device will request a new IP address from the DHCP server.</p>"
        "<p>Check the serial console for the assigned IP address.</p>"
        "<p>Then reconnect manually using the new address.</p>"
        "</body></html>");

      tcp_write(tpcb, html, strlen(html), TCP_WRITE_FLAG_COPY);
    }

    else if (strstr(req, "mode=static") != NULL) {
      char ip_buf[16];
      char mask_buf[16];
      char gw_buf[16];
      ip4_addr_t new_ip, new_mask, new_gw;

      printf("HTTP: apply_network STATIC\r\n");

      if (parse_ipv4_param(req, "ip=", &new_ip) &&
          parse_ipv4_param(req, "mask=", &new_mask) &&
          parse_ipv4_param(req, "gw=", &new_gw)) {

    	/* Update stored static IPv4 settings before applying them. */
        ip4_addr_copy(net_cfg.ip, new_ip);
        ip4_addr_copy(net_cfg.netmask, new_mask);
        ip4_addr_copy(net_cfg.gw, new_gw);

        requested_mode = NET_MODE_STATIC;
        pending_mode_change = 1;

        printf("HTTP: static config updated\r\n");

        ip4addr_ntoa_r(&net_cfg.ip, ip_buf, sizeof(ip_buf));
        ip4addr_ntoa_r(&net_cfg.netmask, mask_buf, sizeof(mask_buf));
        ip4addr_ntoa_r(&net_cfg.gw, gw_buf, sizeof(gw_buf));

        snprintf(html, sizeof(html),
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/html\r\n\r\n"
          "<html><head><title>Static requested</title></head><body>"
          "<h1>Network mode change requested: STATIC</h1>"
          "<p>New IP: %s</p>"
          "<p>Netmask: %s</p>"
          "<p>Gateway: %s</p>"
          "<p>Reconnect manually using: "
          "<a href=\"http://%s/\">http://%s/</a></p>"
          "</body></html>",
          ip_buf, mask_buf, gw_buf, ip_buf, ip_buf);
      } else {
        snprintf(html, sizeof(html),
          "HTTP/1.1 400 Bad Request\r\n"
          "Content-Type: text/html\r\n\r\n"
          "<html><body>"
          "<h1>Invalid static IP settings</h1>"
          "<p>Please provide valid IP, mask and gateway values.</p>"
          "</body></html>");
      }

      tcp_write(tpcb, html, strlen(html), TCP_WRITE_FLAG_COPY);
    }

    else {
      snprintf(html, sizeof(html),
        "HTTP/1.1 400 Bad Request\r\n"
        "Content-Type: text/html\r\n\r\n"
        "<html><body><h1>Invalid network mode</h1></body></html>");

      tcp_write(tpcb, html, strlen(html), TCP_WRITE_FLAG_COPY);
    }
  }

  else if (strstr(req, "GET /apply_camera?") != NULL) {
    char html[512];
    cam_resolution_t new_res;
    cam_fps_t new_fps;

    printf("HTTP: apply_camera request\r\n");

    if (camera_get_resolution(req, &new_res) &&
        camera_get_fps(req, &new_fps)) {

      /* Phase 1 requirement: update settings locally only. */
      net_cfg.resolution = new_res;
      net_cfg.fps        = new_fps;

      snprintf(html, sizeof(html),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html\r\n\r\n"
        "<html><body>"
        "<h1>Camera settings updated</h1>"
        "<p>Resolution: %s</p>"
        "<p>Frame rate: %s</p>"
        "</body></html>",
        cam_resolution_to_string(net_cfg.resolution),
        cam_fps_to_string(net_cfg.fps));
    } else {
      snprintf(html, sizeof(html),
        "HTTP/1.1 400 Bad Request\r\n"
        "Content-Type: text/html\r\n\r\n"
        "<html><body>"
        "<h1>Invalid camera settings</h1>"
        "</body></html>");
    }

    tcp_write(tpcb, html, strlen(html), TCP_WRITE_FLAG_COPY);
  }

  else {
    /* Home page uses deferred close via http_sent() */
    http_send_home(tpcb);
    close_now = 0;
  }

  tcp_recved(tpcb, p->tot_len);
  pbuf_free(p);

  if (close_now) {
    if (tcp_close(tpcb) != ERR_OK) {
      tcp_abort(tpcb);
      return ERR_ABRT;
    }
  }

  return ERR_OK;
}

/* Accept one new HTTP connection and install the receive callback. */
static err_t http_accept(void *arg, struct tcp_pcb *newpcb, err_t err)
{
  LWIP_UNUSED_ARG(arg);
  LWIP_UNUSED_ARG(err);

  tcp_recv(newpcb, http_recv);
  return ERR_OK;
}

/* Create and start the basic HTTP server on port 80. */
static void http_server_init(void)
{
  http_pcb = tcp_new();
  if (http_pcb != NULL) {
    if (tcp_bind(http_pcb, IP_ADDR_ANY, 80) == ERR_OK) {
      http_pcb = tcp_listen(http_pcb);
      tcp_accept(http_pcb, http_accept);
    }
  }
}
