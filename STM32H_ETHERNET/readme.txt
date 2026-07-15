to transform image to binary data use this command in CMD :
python source adress to the file IMGtoBin.py source adress to the picture.jpg destination adress to ..\..\\Core\Inc\mjpeg_image.h

example : 
python C:\Users\Hafida\STM32CubeIDE\workspace_1.15.1\STM32H_ETHERNET\STM32H_ETHERNET\IMGtoBin.py C:\Users\Hafida\STM32CubeIDE\workspace_1.15.1\STM32H_ETHERNET\STM32H_ETHERNET\test.jpg C:\Users\Hafida\STM32CubeIDE\workspace_1.15.1\STM32H_ETHERNET\STM32H_ETHERNET\Core\Inc\mjpeg_image.h



if you regenerate the code with cubmex make this changes in this files :

main.c : add this library in /* USER CODE BEGIN Includes */: 
#include "ethernetif.h"
#include "lwip/netif.h"
#include "string.h"
#include "stdint.h"

move this part of code after if (BSP_COM_Init(COM1, &BspCOMInit) != BSP_ERROR_NONE){Error_Handler();} : the 300ms delay is necessarely to run the web page properly in run mode 
// time to initialise the lwip for run mode
  HAL_Delay(300);
  MX_LWIP_Init();


in the file ethernetif.c (adresse \LWIP\Target\ethernetif.c) in function static err_t low_level_output(struct netif *netif, struct pbuf *p) after Txbuffer[i].len = q->len; this part of code : 
/* Flush D-Cache for ce segment avant DMA */
uint32_t addr = (uint32_t)Txbuffer[i].buffer;
uint32_t size = Txbuffer[i].len;
uint32_t aligned_addr  = addr & ~0x1F;             // alignÃ© sur 32 bytes
uint32_t aligned_size  = ((addr + size + 31) & ~0x1F) - aligned_addr;
SCB_CleanDCache_by_Addr((uint32_t*)aligned_addr, aligned_size);

in the file lwipopts.h (adresse \LWIP\Target\lwipopts.h) in this part : /* LwIP Stack Parameters (modified compared to initialization value in opt.h) -*/
/* Parameters set in STM32CubeMX LwIP Configuration GUI -*/  comment these 2 lines because they existe in user code begin 1:

//#define MEM_SIZE 131048
//#define TCP_SND_QUEUELEN 9 