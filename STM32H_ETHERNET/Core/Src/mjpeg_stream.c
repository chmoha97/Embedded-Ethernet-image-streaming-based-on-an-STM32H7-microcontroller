#include "lwip/tcp.h"
#include "mjpeg_image.h"
#include "net_web_if.h"
#include <stdio.h>
#include <string.h>

static struct tcp_pcb *mjpeg_listen_pcb;
static void mjpeg_send_next_frame(struct tcp_pcb *tpcb);

typedef struct {
  const uint8_t *data;
  uint32_t len;
  uint32_t off;
  struct tcp_pcb *pcb;
  uint32_t next_send_tick;
  uint8_t waiting;
  uint8_t active;

  char header_buf[128];
  uint16_t header_len;
  uint16_t header_off;
  uint8_t sending_header;
} mjpeg_client_t;

static mjpeg_client_t mjpeg_client;

static uint32_t mjpeg_frame_count = 0;
//static uint32_t mjpeg_last_log_tick = 0;

/*static uint32_t mjpeg_fps_to_delay_ms(void)
{
  const net_config_t *cfg = net_get_config();

  switch (cfg->fps)
  {
    case CAM_FPS_1:  return 1000;
    case CAM_FPS_3:  return 333;
    case CAM_FPS_5:  return 200;
    case CAM_FPS_10: return 100;
    case CAM_FPS_15: return 66;
    default:         return 200;
  }
}
*/
static void mjpeg_try_send(struct tcp_pcb *tpcb)
{
  err_t err;
  u16_t remaining;
  u16_t snd;
  u16_t chunk;

  while (mjpeg_client.sending_header && (mjpeg_client.header_off < mjpeg_client.header_len))
  {
    remaining = (u16_t)(mjpeg_client.header_len - mjpeg_client.header_off);
    snd = tcp_sndbuf(tpcb);

    if (snd == 0)
    {
      tcp_output(tpcb);
      return;
    }

    chunk = remaining;
    if (chunk > snd)
    {
      chunk = snd;
    }

    err = tcp_write(tpcb, &mjpeg_client.header_buf[mjpeg_client.header_off], chunk, TCP_WRITE_FLAG_COPY);
    if (err != ERR_OK)
    {
      tcp_output(tpcb);
      return;
    }

    mjpeg_client.header_off += chunk;
  }

  if (mjpeg_client.sending_header && (mjpeg_client.header_off >= mjpeg_client.header_len))
  {
    mjpeg_client.sending_header = 0;
  }

  while (!mjpeg_client.sending_header && (mjpeg_client.off < mjpeg_client.len))
  {
    remaining = (u16_t)(mjpeg_client.len - mjpeg_client.off);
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

    err = tcp_write(tpcb, &mjpeg_client.data[mjpeg_client.off], chunk, TCP_WRITE_FLAG_COPY);
    if (err != ERR_OK)
    {
      break;
    }

    mjpeg_client.off += chunk;
  }

  tcp_output(tpcb);

  if (!mjpeg_client.sending_header && (mjpeg_client.off >= mjpeg_client.len))
  {
    mjpeg_client.waiting = 1;
    mjpeg_client.next_send_tick = HAL_GetTick() + 50;
  }
}

static err_t mjpeg_sent(void *arg, struct tcp_pcb *tpcb, u16_t len)
{
  LWIP_UNUSED_ARG(arg);
  LWIP_UNUSED_ARG(len);
  printf("MJPEG: sent ack len=%u off=%lu total=%lu\r\n",
           len, mjpeg_client.off, mjpeg_client.len);
  if (mjpeg_client.sending_header || (mjpeg_client.off < mjpeg_client.len))
  {
    mjpeg_try_send(tpcb);
  }

  return ERR_OK;
}

static void mjpeg_send_next_frame(struct tcp_pcb *tpcb)
{
  mjpeg_frame_count++;

  /*if ((HAL_GetTick() - mjpeg_last_log_tick) >= 1000)
  {
    printf("MJPEG: frames_last_1s=%lu\r\n", (unsigned long)mjpeg_frame_count);
    mjpeg_frame_count = 0;
    mjpeg_last_log_tick = HAL_GetTick();
  }
   */
  mjpeg_client.header_len = (uint16_t)snprintf(mjpeg_client.header_buf, sizeof(mjpeg_client.header_buf),
    "--frame\r\n"
    "Content-Type: image/jpeg\r\n"
    "Content-Length: %u\r\n"
    "\r\n",
    demo_jpeg_len);

  mjpeg_client.header_off = 0;
  mjpeg_client.sending_header = 1;

  mjpeg_client.data = demo_jpeg;
  mjpeg_client.len = demo_jpeg_len;
  mjpeg_client.off = 0;
  mjpeg_client.waiting = 0;

  mjpeg_try_send(tpcb);
}

static void mjpeg_err(void *arg, err_t err)
{
  LWIP_UNUSED_ARG(arg);
  printf("MJPEG: connection closed/error err=%d\r\n", err);
  mjpeg_client.active = 0;
}

static err_t mjpeg_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
  LWIP_UNUSED_ARG(arg);

  if ((p == NULL) || (err != ERR_OK))
  {
    printf("MJPEG: client disconnected\r\n");

    if (p != NULL)
    {
      tcp_recved(tpcb, p->tot_len);
      pbuf_free(p);
    }

    tcp_arg(tpcb, NULL);
    tcp_sent(tpcb, NULL);
    tcp_recv(tpcb, NULL);
    tcp_err(tpcb, NULL);
    tcp_close(tpcb);

    mjpeg_client.active = 0;

    return ERR_OK;
  }

  tcp_recved(tpcb, p->tot_len);
  pbuf_free(p);

  return ERR_OK;
}

static err_t mjpeg_accept(void *arg, struct tcp_pcb *newpcb, err_t err)
{
  static const char header[] =
    "HTTP/1.1 200 OK\r\n"
    "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
    "Cache-Control: no-cache\r\n"
    "\r\n";

  LWIP_UNUSED_ARG(arg);
  LWIP_UNUSED_ARG(err);

  if (mjpeg_client.active)
  {
    printf("MJPEG: rejecting extra connection\r\n");
    tcp_close(newpcb);
    return ERR_OK;
  }

  printf("MJPEG: client connected\r\n");

  tcp_write(newpcb, header, sizeof(header) - 1, TCP_WRITE_FLAG_COPY);

  mjpeg_client.pcb = newpcb;
  mjpeg_client.active = 1;

  tcp_arg(newpcb, newpcb);
  tcp_sent(newpcb, mjpeg_sent);
  tcp_err(newpcb, mjpeg_err);
  printf("MJPEG: sending frame len=%u sndbuf=%u\r\n",
           demo_jpeg_len, tcp_sndbuf(newpcb));
  tcp_recv(newpcb, mjpeg_recv);   /* <-- ajout obligatoire */
  mjpeg_send_next_frame(newpcb);

  return ERR_OK;
}

void mjpeg_server_poll(void)
{
  if (mjpeg_client.active && mjpeg_client.waiting)
  {
    if ((int32_t)(HAL_GetTick() - mjpeg_client.next_send_tick) >= 0)
    {
      mjpeg_client.waiting = 0;
      mjpeg_send_next_frame(mjpeg_client.pcb);
    }
  }
}

void mjpeg_server_init(void)
{
  err_t err;

  memset(&mjpeg_client, 0, sizeof(mjpeg_client));

  mjpeg_listen_pcb = tcp_new();
  if (mjpeg_listen_pcb == NULL)
  {
    printf("MJPEG: tcp_new failed\r\n");
    return;
  }

  err = tcp_bind(mjpeg_listen_pcb, IP_ADDR_ANY, 8080);
  if (err != ERR_OK)
  {
    printf("MJPEG: tcp_bind failed err=%d\r\n", err);
    return;
  }

  mjpeg_listen_pcb = tcp_listen(mjpeg_listen_pcb);
  if (mjpeg_listen_pcb == NULL)
  {
    printf("MJPEG: tcp_listen failed\r\n");
    return;
  }

  tcp_accept(mjpeg_listen_pcb, mjpeg_accept);

  printf("MJPEG: listening on port 8080\r\n");
}
