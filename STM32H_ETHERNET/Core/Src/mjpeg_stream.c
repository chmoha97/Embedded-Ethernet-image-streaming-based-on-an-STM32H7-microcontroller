/*
 * mjpeg_stream.c
 *
 * Phase 1 MJPEG demonstration server.
 *
 * This module exposes a simple MJPEG-over-HTTP stream on TCP port 8080.
 * It repeatedly sends the same fixed JPEG image as successive multipart frames.
 *
 * Purpose:
 * - validate Ethernet connectivity,
 * - validate browser/client compatibility with multipart MJPEG,
 * - validate lwIP-based TCP streaming on STM32.
 *
 * This is a demonstration stream only: no live camera capture is used yet.
 */

#include "lwip/tcp.h"
#include "mjpeg_image.h"
#include "net_web_if.h"
#include <stdio.h>
#include <string.h>

static struct tcp_pcb *mjpeg_listen_pcb;
static void mjpeg_send_next_frame(struct tcp_pcb *tpcb);

/*
 * Runtime state for the single MJPEG client supported in Phase 1.
 *
 * This structure stores transmission progress for the current connection:
 * - multipart frame header state,
 * - JPEG payload state,
 * - frame pacing (next_send_tick / waiting),
 * as well as the associated TCP PCB.
 *
 * It is not persistent user configuration.
 */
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

/*
 * Simple frame counter for debug/metrics.
 * Can be used to log the number of frames sent per second.
 */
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

/*
 * Queue as much pending MJPEG data as possible into the lwIP TCP send buffer.
 *
 * The stream is sent in two phases:
 *  1) multipart MJPEG frame header,
 *  2) JPEG payload itself.
 *
 * lwIP may not accept the full frame at once, so this function pushes data
 * in chunks limited by tcp_sndbuf() and resumes later from the sent callback.
 */
static void mjpeg_try_send(struct tcp_pcb *tpcb)
{
	err_t err;
	u32_t remaining;
	u16_t snd;
	u16_t chunk;

	/* Send the multipart frame header first. */
	while (mjpeg_client.sending_header && (mjpeg_client.header_off < mjpeg_client.header_len))
	{
		remaining = (u32_t)(mjpeg_client.header_len - mjpeg_client.header_off);
		snd = tcp_sndbuf(tpcb);

		if (snd == 0)
		{
			/*
			 * Nothing more can be queued for now; flush queued data and wait
			 * for the next ACK before attempting to send more.
			 */
			tcp_output(tpcb);
			return;
		}

		chunk = (remaining > snd) ? snd : (u16_t)remaining;

		err = tcp_write(tpcb, &mjpeg_client.header_buf[mjpeg_client.header_off], chunk, TCP_WRITE_FLAG_COPY);
		if (err != ERR_OK)
		{
			/*
			 * If lwIP refuses more data at this point, flush what is already
			 * queued and retry later from the sent callback.
			 */
			tcp_output(tpcb);
			return;
		}

		mjpeg_client.header_off += chunk;
	}

	/* Header fully queued, continue with JPEG payload. */
	if (mjpeg_client.sending_header && (mjpeg_client.header_off >= mjpeg_client.header_len))
	{
		mjpeg_client.sending_header = 0;
	}

	/* Queue JPEG payload data in multiple chunks if needed. */
	while (!mjpeg_client.sending_header && (mjpeg_client.off < mjpeg_client.len))
	{
		remaining = (u32_t)(mjpeg_client.len - mjpeg_client.off);
		snd = tcp_sndbuf(tpcb);

		if (snd == 0)
		{
			/* Send buffer full for now; data already queued will be sent by lwIP. */
			break;
		}

		chunk = (remaining > snd) ? snd : (u16_t)remaining;

		err = tcp_write(tpcb, &mjpeg_client.data[mjpeg_client.off], chunk, TCP_WRITE_FLAG_COPY);
		if (err != ERR_OK)
		{
			/*
			 * Stop queuing this frame at the first error; any successfully queued
			 * bytes will be sent, and we can resume from mjpeg_sent().
			 */
			break;
		}

		mjpeg_client.off += chunk;
	}

	/* Ask lwIP to transmit queued TCP data now. */
	tcp_output(tpcb);

	/*
	 * Once the full frame has been queued into lwIP, arm the delay before
	 * queuing the next repeated frame.
	 */
	if (!mjpeg_client.sending_header && (mjpeg_client.off >= mjpeg_client.len))
	{
		mjpeg_client.waiting = 1;
		mjpeg_client.next_send_tick = HAL_GetTick() + 50;
	}
}

/*
 * Called by lwIP when previously queued TCP data has been acknowledged.
 *
 * If the multipart header or JPEG payload could not be fully queued earlier,
 * continue queuing the remaining bytes here.
 */
static err_t mjpeg_sent(void *arg, struct tcp_pcb *tpcb, u16_t len)
{
	LWIP_UNUSED_ARG(arg);
	LWIP_UNUSED_ARG(len);

	// For debug purpose:
	// printf("MJPEG: sent ack len=%u off=%lu total=%lu\r\n",
	//          len, mjpeg_client.off, mjpeg_client.len);

	if (mjpeg_client.sending_header || (mjpeg_client.off < mjpeg_client.len))
	{
		mjpeg_try_send(tpcb);
	}

	return ERR_OK;
}

/*
 * Prepare and start transmission of the next MJPEG frame.
 *
 * In Phase 1, the "next frame" is always the same fixed JPEG image.
 * Frame counting is only used for optional debug logging.
 */
static void mjpeg_send_next_frame(struct tcp_pcb *tpcb)
{
	mjpeg_frame_count++;

	/*
  if ((HAL_GetTick() - mjpeg_last_log_tick) >= 1000)
  {
    printf("MJPEG: frames_last_1s=%lu\r\n", (unsigned long)mjpeg_frame_count);
    mjpeg_frame_count = 0;
    mjpeg_last_log_tick = HAL_GetTick();
  }
	 */

	/* Build one multipart MJPEG section header for the fixed JPEG image. */
	mjpeg_client.header_len = (uint16_t)snprintf(mjpeg_client.header_buf, sizeof(mjpeg_client.header_buf),
			"\r\n"
			"--frame\r\n"
			"Content-Type: image/jpeg\r\n"
			"Content-Length: %u\r\n"
			"\r\n",
			demo_jpeg_len);

	mjpeg_client.header_off = 0;
	mjpeg_client.sending_header = 1;

	/* Select the fixed demonstration JPEG image. */
	mjpeg_client.data = demo_jpeg;
	mjpeg_client.len = demo_jpeg_len;
	mjpeg_client.off = 0;
	mjpeg_client.waiting = 0;

	mjpeg_try_send(tpcb);
}

/*
 * Called by lwIP when the TCP connection is aborted or closed with error.
 *
 * This marks the MJPEG client state as inactive and logs the error code.
 */
static void mjpeg_err(void *arg, err_t err)
{
	LWIP_UNUSED_ARG(arg);
	printf("MJPEG: connection closed/error err=%d\r\n", err);
	mjpeg_client.active = 0;
}

/*
 * Handle incoming TCP data from the MJPEG client.
 *
 * After the HTTP MJPEG stream has been opened, the server does not interpret
 * further client data. Any received buffers are simply acknowledged and
 * released so lwIP flow control remains consistent.
 *
 * If the peer closes the connection or an error occurs, cleanup follows.
 */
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

		/* Detach callbacks and close the TCP connection. */
		tcp_arg(tpcb, NULL);
		tcp_sent(tpcb, NULL);
		tcp_recv(tpcb, NULL);
		tcp_err(tpcb, NULL);
		tcp_close(tpcb);

		mjpeg_client.active = 0;

		return ERR_OK;
	}

	/* Consume request data so lwIP can continue normal TCP flow control. */
	tcp_recved(tpcb, p->tot_len);
	pbuf_free(p);

	return ERR_OK;
}

/*
 * Accept one new MJPEG client connection.
 *
 * Phase 1 intentionally supports only one active client at a time
 * to keep RAM usage and state handling simple.
 */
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

	/* Send the HTTP MJPEG stream header first. */
	tcp_write(newpcb, header, sizeof(header) - 1, TCP_WRITE_FLAG_COPY);

	mjpeg_client.pcb = newpcb;
	mjpeg_client.active = 1;

	/* Register callbacks for this MJPEG TCP connection. */
	tcp_arg(newpcb, newpcb);
	tcp_sent(newpcb, mjpeg_sent);
	tcp_err(newpcb, mjpeg_err);

	// For debug purpose:
	// printf("MJPEG: sending frame len=%u sndbuf=%u\r\n",
	//   demo_jpeg_len_6, tcp_sndbuf(newpcb));

	tcp_recv(newpcb, mjpeg_recv);

	/* Start the first repeated fixed JPEG frame immediately. */
	mjpeg_send_next_frame(newpcb);

	return ERR_OK;
}

/*
 * Periodic service function called from the main loop.
 *
 * When the frame delay has expired, queue the next repeated JPEG frame.
 * This implements simple pacing without using lwIP timers.
 */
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

/*
 * Create and start the MJPEG TCP server on port 8080.
 *
 * This function:
 * - allocates a TCP PCB,
 * - binds it to port 8080,
 * - switches it to listen mode,
 * - registers the accept callback.
 *
 * On success, the server logs that it is listening.
 */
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
