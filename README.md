# Embedded Ethernet image streaming based on an STM32H7 microcontroller

This project is a an Embedded Ethernet image streaming based on an STM32H7 microcontroller (NUCLEOH-753ZI), lwIP, and the STM32 HAL Ethernet driver.

The project currently provides:
- an HTTP configuration page,
- an MJPEG stream image,
- DHCP or static IPv4 configuration,
- local storage of camera settings such as resolution and frame rate.

The MJPEG server repeatedly sends a fixed JPEG image over HTTP multipart MJPEG.
The resolution and FPS settings are stored locally only and are not yet applied to a live camera capture pipeline.

## Demo

A short demonstration video shows:
- the embedded HTTP configuration page,
- the swicth between IP STATIC and DHCP ( I used OPENDHCP SERVER to simulate DHCP)
- Camera parameter.
- the MJPEG image stream accessible from a web browser/VLC.

[Link to demo video] : Demonstrator/Demo.mp4 or https://youtu.be/HCVrVzO_Emk?si=JU-gxzzUqcRAVE7F

## Hardware setup

![STM32H7 Nucleo Ethernet setup] in folder Wiring/wiring.jpg

The board is powered over microUSB and connected via Ethernet to the local network.
## Project structure

Main customized modules:
- `net_web_if.c`: embedded HTTP configuration interface,
- `mjpeg_stream.c`: MJPEG streaming server,
- `ethernetif.c`: lwIP Ethernet low-level interface,
- `lwipopts.h`: lwIP configuration overrides,
- `mjpeg_image.h`: generated JPEG image data stored as a C header.

to test the image use the link : 
http://ip_adresse:8080/stream.mjpg
for example DHCP : http://192.168.10.100:8080/stream.mjpg
for example static IP : http://192.168.10.2:8080/stream.mjpg

## Convert a JPEG image to `mjpeg_image.h`

To convert a JPEG image into binary data stored in `mjpeg_image.h`, use the following command in Windows CMD:

```bash
python <path-to-IMGtoBin.py> <path-to-image.jpg> <path-to-output-mjpeg_image.h>
```

Example:

```bash
python C:\Users\....\STM32CubeIDE\workspace_1.15.1\STM32H_ETHERNET\STM32H_ETHERNET\IMGtoBin.py C:\Users\......\STM32CubeIDE\workspace_1.15.1\STM32H_ETHERNET\STM32H_ETHERNET\test.jpg C:\Users\.....\STM32CubeIDE\workspace_1.15.1\STM32H_ETHERNET\STM32H_ETHERNET\Core\Inc\mjpeg_image.h
```

## Required changes after STM32CubeMX regeneration

If the project is regenerated with STM32CubeMX, the following manual changes must be re-applied.

### 1. Update `main.c`

Inside:

```c
/* USER CODE BEGIN Includes */
```

add:

```c
#include "ethernetif.h"
#include "lwip/netif.h"
#include "string.h"
#include "stdint.h"
```

Then move the lwIP initialization sequence so that it is placed after:

```c
if (BSP_COM_Init(COM1, &BspCOMInit) != BSP_ERROR_NONE) { Error_Handler(); }
```

Code to place there:

```c
// Time required to initialize lwIP properly in run mode
HAL_Delay(300);
MX_LWIP_Init();
```

The 300 ms delay is required for the web page to work properly in run mode.

### 2. Update `ethernetif.c`

File location:

```text
LWIP\Target\ethernetif.c
```

In the function:

```c
static err_t low_level_output(struct netif *netif, struct pbuf *p)
```

add the following code immediately after:

```c
Txbuffer[i].len = q->len;
```

Code to add:

```c
/* Flush D-Cache for this segment before DMA transmission */
uint32_t addr = (uint32_t)Txbuffer[i].buffer;
uint32_t size = Txbuffer[i].len;
uint32_t aligned_addr = addr & ~0x1F;
uint32_t aligned_size = ((addr + size + 31U) & ~0x1F) - aligned_addr;

SCB_CleanDCache_by_Addr((uint32_t*)aligned_addr, aligned_size);
```

Important: this modification is inserted inside generated code and is not protected by a CubeMX user code section, so it may be lost after regeneration and must be restored manually.

### 3. Update `lwipopts.h`

File location:

```text
LWIP\Target\lwipopts.h
```

In this section:

```c
/* LwIP Stack Parameters (modified compared to initialization value in opt.h) */
/* Parameters set in STM32CubeMX LwIP Configuration GUI */
```

comment out these two lines:

```c
//#define MEM_SIZE 131048
//#define TCP_SND_QUEUELEN 9
```

These definitions already exist in `USER CODE BEGIN 1`, so they should not remain duplicated.

### 4. Update `lwip.c`

File location:

```text
LWIP\App\lwip.c
```

Ensure these headers are included at the top of `lwip.c`:

```c
#include "lwip.h"
#include "lwip/init.h"
#include "lwip/netif.h"
#if defined ( __CC_ARM )  /* MDK ARM Compiler */
#include "lwip/sio.h"
#endif /* MDK ARM Compiler */
#include "ethernetif.h"
#include "main.h"
#include "net_web_if.h"
```

Add inside `/* USER CODE BEGIN 0 */`:

```c
extern void mjpeg_server_init(void);
extern void mjpeg_server_poll(void);
```

Replace the content of `MX_LWIP_Init()` with:

```c
void MX_LWIP_Init(void)
{
    lwip_init();

    IP4_ADDR(&ipaddr, 0, 0, 0, 0);
    IP4_ADDR(&netmask, 0, 0, 0, 0);
    IP4_ADDR(&gw, 0, 0, 0, 0);

    netif_add(&gnetif, &ipaddr, &netmask, &gw, NULL, &ethernetif_init, &ethernet_input);
    netif_set_default(&gnetif);
    netif_set_link_callback(&gnetif, ethernet_link_status_updated);

    /* USER CODE BEGIN 3 */
    net_web_init(&gnetif);
    mjpeg_server_init();
    /* USER CODE END 3 */
}
```

In `MX_LWIP_Process()`, make sure `net_web_poll(&gnetif);` and
`mjpeg_server_poll();` are present inside `/* USER CODE BEGIN 4_3 */`:

```c
/* USER CODE BEGIN 4_3 */
  net_web_poll(&gnetif);
  mjpeg_server_poll();
/* USER CODE END 4_3 */
```

### 5. Update `STM32H753ZITX_FLASH.ld`

After the line:

```ld
} >RAM_D2
```

add the following code (if it is not already present):

```ld
.lwip_sec (NOLOAD) :
  {
    . = ABSOLUTE(0x30040000);
    *(.RxDecripSection) 

    . = ABSOLUTE(0x30040060);
    *(.TxDecripSection)

    . = ABSOLUTE(0x30040200);
    *(.Rx_PoolSection) 
  } >RAM_D2
```

This section reserves fixed addresses in RAM_D2 for Ethernet DMA
descriptors and the Rx buffer pool used by lwIP and HAL ETH on STM32H7.

## Notes

- Keep the STM32CubeMX option **Keep User Code when re-generating** enabled.
- Some project-specific fixes are outside protected user code sections, especially in `ethernetif.c`, so they are not preserved automatically after regeneration.
- After each regeneration, verify that all required manual changes are still present before building and flashing the firmware.
