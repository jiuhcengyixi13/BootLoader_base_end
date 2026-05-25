#ifndef __INT_BOOTLOADER_H
#define __INT_BOOTLOADER_H

#include "usart.h"
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#define BOOTLOADER_UART_REC_BUFF_LEN 512

// 程序写入的起始位置=>A区的的起始A地址 假设B区16k A区512-16k 0x7c000总大小
#define APP_START_ADDRESS 0x08004000
#define APP_END_ADDR 0x08080000
// [旧代码] #define APP_TOP_ADDR 0x20000000
// [BUG修复] 原宏名 APP_TOP_ADDR 有误导性(值0x20000000是SRAM起始而非"顶部")，
//           且栈顶校验逻辑有漏洞。改为明确的SRAM地址范围校验。
#define SRAM_START_ADDR    0x20000000  /* SRAM起始地址 (原APP_TOP_ADDR) */
#define SRAM_END_ADDR      0x20010000  /* SRAM结束地址 (64KB) */
#define RECEIVE_TIMEOUT_MS 2000

void Int_bootloader_init(void);
void Int_flash_erase(void);
void Int_flash_write_halfword(void);
void Int_bootloader_jump_to_app(void);
uint8_t Int_bootloader_check_timeout(void);
void Int_bootloader_show_progress(void);

#endif
