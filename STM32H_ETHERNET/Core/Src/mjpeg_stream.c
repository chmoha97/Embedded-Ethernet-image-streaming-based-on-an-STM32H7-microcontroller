#include "lwip/tcp.h"
#include "mjpeg_image.h"
#include <stdio.h>
#include <string.h>

static struct tcp_pcb *mjpeg_listen_pcb;

#define MJPEG_TXBUF_SIZE 512

typedef struct {
  const uint8_t *data;
  uint32_t len;
  uint32_t off;
} mjpeg_client_t;

static mjpeg_client_t mjpeg_client;

static void mjpeg_try_send(struct tcp_pcb *tpcb)
{
  err_t err;
  u16_t remaining;
  u16_t snd;
  u16_t chunk;

  while (mjpeg_client.off < mjpeg_client.len)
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
      printf("MJPEG: tcp_write error=%d off=%lu chunk=%u sndbuf=%u\r\n",
             err, mjpeg_client.off, chunk, snd);
      break;
    }

    mjpeg_client.off += chunk;
  }

  tcp_output(tpcb);

  if (mjpeg_client.off >= mjpeg_client.len)
  {
    printf("MJPEG: frame fully sent (%lu bytes)\r\n", mjpeg_client.len);
  }
}

static err_t mjpeg_sent(void *arg, struct tcp_pcb *tpcb, u16_t len)
{
  LWIP_UNUSED_ARG(arg);

  printf("MJPEG: sent ack len=%u off=%lu total=%lu\r\n",
         len, mjpeg_client.off, mjpeg_client.len);

  if (mjpeg_client.off < mjpeg_client.len)
  {
    mjpeg_try_send(tpcb);
  }
  else
  {
    printf("MJPEG: closing after frame (etape 3)\r\n");
    tcp_arg(tpcb, NULL);
    tcp_sent(tpcb, NULL);
    tcp_close(tpcb);
  }

  return ERR_OK;
}

static err_t mjpeg_accept(void *arg, struct tcp_pcb *newpcb, err_t err)
{
  static char full_buf[MJPEG_TXBUF_SIZE];
  int hdr_len;

  LWIP_UNUSED_ARG(arg);
  LWIP_UNUSED_ARG(err);

  printf("MJPEG: client connected\r\n");

  hdr_len = snprintf(full_buf, sizeof(full_buf),
    "HTTP/1.1 200 OK\r\n"
    "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
    "Cache-Control: no-cache\r\n"
    "\r\n"
    "--frame\r\n"
    "Content-Type: image/jpeg\r\n"
    "Content-Length: %u\r\n"
    "\r\n",
    demo_jpeg_len);

  /* On envoie d'abord l'entete + boundary via tcp_write direct (petit, tient toujours) */
  tcp_write(newpcb, full_buf, (u16_t)hdr_len, TCP_WRITE_FLAG_COPY);

  /* Puis on prepare l'envoi progressif de l'image via le mecanisme tcp_sent */
  mjpeg_client.data = demo_jpeg;
  mjpeg_client.len = demo_jpeg_len;
  mjpeg_client.off = 0;

  tcp_arg(newpcb, NULL);
  tcp_sent(newpcb, mjpeg_sent);

  printf("MJPEG: sending frame len=%u sndbuf=%u\r\n",
         demo_jpeg_len, tcp_sndbuf(newpcb));

  mjpeg_try_send(newpcb);

  return ERR_OK;
}

void mjpeg_server_init(void)
{
  err_t err;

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
