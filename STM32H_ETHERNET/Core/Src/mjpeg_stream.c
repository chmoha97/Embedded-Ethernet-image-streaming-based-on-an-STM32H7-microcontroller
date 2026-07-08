#include "lwip/tcp.h"
#include <stdio.h>

static struct tcp_pcb *mjpeg_listen_pcb;

static err_t mjpeg_accept(void *arg, struct tcp_pcb *newpcb, err_t err)
{
  LWIP_UNUSED_ARG(arg);
  LWIP_UNUSED_ARG(err);

  printf("MJPEG: client connected\r\n");

  /* Pour l'etape 1 : rien d'autre, on ferme tout de suite */
  tcp_close(newpcb);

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
