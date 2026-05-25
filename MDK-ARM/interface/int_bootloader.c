
/**
 * @file int_bootloader.c
 * @brief Bootloader串口接收与Flash写入实现
 * @details 实现通过串口空闲中断接收应用程序，分包写入Flash，并支持超时自动跳转
 *          完整支持奇偶长度数据的正确拼接，确保Flash写入的完整性
 */

// [旧代码] #include "Int_bootloader.h"  ← 大写 I，与文件名 int_bootloader.h 不一致
// [BUG修复] 文件名是小写 'i'，Windows不区分大小写所以编译能过，但在Linux/MinGW下会报错
#include "int_bootloader.h"

// ==================== 全局变量定义 ====================
// [旧代码] uint16_t g_uart_rec_full_len — 类型为uint16_t，最大只能到65535
// [BUG修复] 改为uint32_t：当接收大文件时(>64KB)，uint16_t会溢出导致显示错误和超时检测失效
// [旧变量定义 — 已在下方新定义中修改，此处保留供参考]
// uint16_t g_uart_rec_full_len = 0;

uint8_t g_uart_rec_buff[BOOTLOADER_UART_REC_BUFF_LEN] = {0}; // 串口接收缓冲区（最大512字节）
uint16_t g_uart_rec_len = 0;                                 // 当前接收帧的数据长度
uint32_t g_uart_rec_full_len = 0;                            // [修改] uint16_t→uint32_t: 累计接收总数据长度，避免大文件溢出
uint32_t g_uart_rec_offset = 0;                              // Flash写入偏移量（相对于APP起始地址）
uint8_t g_last_byte_flag = 0;                                // 遗留单字节标记（1=有遗留，0=无遗留）
uint8_t g_last_byte = 0;                                     // 保存遗留的单字节（用于奇偶长度拼接）
uint8_t g_uart_rx_finish = 0;                                // 接收完成标志位（1=有新数据待处理）
uint32_t g_last_receive_time = 0;                            // 最后一次接收时间戳（用于超时检测）

// [新增] 上一次擦除的Flash页起始地址，用于避免重复擦除同一页导致数据丢失
// 初始值0xFFFFFFFF是一个不可能的有效页地址，确保第一次必然执行擦除
static uint32_t g_last_erased_page = 0xFFFFFFFF;

// [新增] 主循环处理中标志，防止ISR在Flash写入期间覆盖接收缓冲区
// 主循环处理数据时置1，处理完置0，ISR中检测到此标志则暂存数据长度但不重启接收
volatile uint8_t g_busy_processing = 0;

// ==================== [旧函数] Int_flash_erase — 原始版本 ====================
// [致命BUG说明]
// 原逻辑每收到一包(512字节)都会检查并擦除。STM32F103ZET6的Flash页大小是2KB。
// 第1包写入512字节后，第2包到达时检查发现地址已有数据(非0xFF) → 擦除整页 →
// 第1包的数据全部丢失！最终Flash里只有最后几包数据是完整的。
//
// [修复方案]
// 用 g_last_erased_page 追踪已擦除的页地址。只有当写入地址跨越到新页时才擦除。
// 同一页内的多次写入不再触发擦除，完美解决问题。
//
// void Int_flash_erase(void)  ← 原函数签名
// {
//     uint8_t is_erase = 0;
//     uint32_t page_addr = 0;
//     for (uint16_t i = 0; i < g_uart_rec_len; i++)
//     {
//         volatile uint8_t *data = (volatile uint8_t *)(APP_START_ADDRESS + i + g_uart_rec_offset);
//         if (*data != 0xff)
//         {
//             is_erase = 1;
//             page_addr = (APP_START_ADDRESS + i + g_uart_rec_offset) -
//                         ((APP_START_ADDRESS + i + g_uart_rec_offset) % FLASH_PAGE_SIZE);
//             break;
//         }
//     }
//     if (is_erase)
//     {
//         FLASH_EraseInitTypeDef erase_init;
//         erase_init.TypeErase = FLASH_TYPEERASE_PAGES;
//         erase_init.Banks = FLASH_BANK_1;
//         erase_init.PageAddress = page_addr;
//         erase_init.NbPages = 1;
//         uint32_t page_error = 0;
//         HAL_FLASHEx_Erase(&erase_init, &page_error);
//     }
// }
// ==================== 旧函数结束 ====================

/**
 * @brief 擦除指定的Flash页（若需要）
 * @param page_addr 页起始地址（必须页对齐）
 */
static void Int_flash_erase_page(uint32_t page_addr)
{
    // 检查该页是否需要擦除（页内是否全为0xFF）
    uint8_t need_erase = 0;
    for (uint32_t addr = page_addr; addr < page_addr + FLASH_PAGE_SIZE; addr++)
    {
        if (*(volatile uint8_t *)addr != 0xFF)
        {
            need_erase = 1;
            break;
        }
    }

    if (need_erase)
    {
        FLASH_EraseInitTypeDef erase_init;
        erase_init.TypeErase = FLASH_TYPEERASE_PAGES;
        erase_init.Banks = FLASH_BANK_1;
        erase_init.PageAddress = page_addr;
        erase_init.NbPages = 1;
        uint32_t page_error = 0;
        HAL_FLASHEx_Erase(&erase_init, &page_error);
    }
}

/**
 * @brief Flash页擦除函数（修复版）
 * @details 按页边界擦除，用 g_last_erased_page 追踪已擦除的页。
 *          ★ 修复了原版每包都擦除导致前包数据丢失的致命Bug ★
 *          ★ 新增跨页处理：一包数据可能跨越两个2KB页，两个页都要检查擦除 ★
 */
void Int_flash_erase(void)
{
    // 计算本包数据的起止地址
    uint32_t start_addr = APP_START_ADDRESS + g_uart_rec_offset;
    uint32_t end_addr = start_addr + g_uart_rec_len; // 不含遗留字节的结束地址
    if (g_last_byte_flag)
        end_addr++; // 有遗留字节时多写一个字节

    uint32_t start_page = start_addr - (start_addr % FLASH_PAGE_SIZE);
    uint32_t end_page = end_addr - (end_addr % FLASH_PAGE_SIZE);

    // 擦除起始页（如果与上次不是同一页）
    if (start_page != g_last_erased_page)
    {
        Int_flash_erase_page(start_page);
    }

    // ★修复跨页问题★ 如果数据跨越了页边界，也需要擦除结束页
    if (end_page != start_page && end_page != g_last_erased_page)
    {
        Int_flash_erase_page(end_page);
    }

    // 记录最后一页为已擦除（下次同一页不重复擦除）
    g_last_erased_page = end_page;
}
/**
 * @brief 带遗留字节的Flash写入函数
 * @details 将上次遗留的单字节与本次数据拼接后以半字为单位写入Flash
 *          适用于上次接收数据长度为奇数，遗留了一个字节的情况
 */
void Int_flash_write_with_last(void)
{
    // 以半字（2字节）为单位遍历接收缓冲区
    for (uint16_t i = 0; i < g_uart_rec_len; i += 2)
    {
        uint16_t data16;
        uint32_t flash_addr = APP_START_ADDRESS + i + g_uart_rec_offset;

        if (i == 0) // 第一个半字：需要与上次遗留的字节拼接
        {
            // 高字节：当前缓冲区第一个字节，低字节：上次遗留的字节
            data16 = (g_uart_rec_buff[i] << 8) | g_last_byte;
        }
        else // 后续半字：直接拼接当前缓冲区的两个连续字节
        {
            data16 = (uint16_t)(g_uart_rec_buff[i - 1] | g_uart_rec_buff[i] << 8);
        }

        HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, flash_addr, data16);
    }
}

/**
 * @brief 无遗留字节的Flash写入函数
 * @details 直接将数据以半字为单位写入Flash
 *          适用于数据长度为偶数，无需拼接遗留字节的情况
 */
void Int_flash_write_no_last(void)
{
    // 以半字（2字节）为单位遍历接收缓冲区
    for (uint16_t i = 0; i < g_uart_rec_len; i += 2)
    {
        uint16_t data16;
        uint32_t flash_addr = APP_START_ADDRESS + i + g_uart_rec_offset;

        // 确保不越界访问
        if (i + 1 < g_uart_rec_len)
        {
            // 高字节：下一个字节，低字节：当前字节（小端序）
            data16 = (uint16_t)(g_uart_rec_buff[i + 1] << 8 | g_uart_rec_buff[i]);
            HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, flash_addr, data16);
        }
    }
}

/**
 * @brief Flash写入调度函数
 * @details 根据当前接收数据长度和遗留字节标志，选择合适的写入方式
 *          处理奇偶长度数据的正确拼接，确保数据完整性
 */
void Int_flash_write_halfword(void)
{
    // 计算总长度（当前帧长度 + 遗留字节数）的奇偶性
    if ((g_uart_rec_len + g_last_byte_flag) % 2 == 0)
    {
        // 总长度为偶数的情况
        if (g_last_byte_flag)
        {
            // 有遗留字节，且当前帧长度为奇数
            Int_flash_write_with_last();
            g_uart_rec_offset += g_uart_rec_len + 1; // 更新偏移量（包含遗留字节）
        }
        else
        {
            // 无遗留字节，且当前帧长度为偶数
            Int_flash_write_no_last();
            g_uart_rec_offset += g_uart_rec_len; // 更新偏移量
        }
        g_last_byte_flag = 0; // 清除遗留字节标志
    }
    else
    {
        // 总长度为奇数的情况
        if (g_last_byte_flag)
        {
            // 有遗留字节，且当前帧长度为偶数
            Int_flash_write_with_last();
            g_last_byte = g_uart_rec_buff[g_uart_rec_len - 1]; // 保存最后一个字节
            g_uart_rec_offset += g_uart_rec_len;
        }
        else
        {
            // 无遗留字节，且当前帧长度为奇数
            Int_flash_write_no_last();
            g_last_byte = g_uart_rec_buff[g_uart_rec_len - 1]; // 保存最后一个字节
            g_uart_rec_offset += g_uart_rec_len - 1;
        }
        g_last_byte_flag = 1; // 设置遗留字节标志
    }
}

/**
 * @brief Bootloader初始化函数
 * @details 初始化串口空闲中断接收，清除标志位，避免启动前接收数据导致溢出
 *          调用后开始监听串口数据
 */
void Int_bootloader_init(void)
{
    // 清除串口溢出标志（ORE）和空闲帧标志（IDLE）
    // 确保启动前串口状态干净，避免误触发中断
    __HAL_UART_CLEAR_OREFLAG(&huart1);
    __HAL_UART_CLEAR_IDLEFLAG(&huart1);

    // 启动串口空闲中断接收
    // 当串口空闲或缓冲区满时触发中断，回调函数为 HAL_UARTEx_RxEventCallback
    HAL_UARTEx_ReceiveToIdle_IT(&huart1, g_uart_rec_buff, BOOTLOADER_UART_REC_BUFF_LEN);
}
/**
 * @brief 串口空闲中断回调函数
 * @param huart UART句柄指针
 * @param Size 本次接收到的数据长度
 * @details 串口空闲中断触发时调用，保存接收数据长度并设置标志位
 *          重新启动接收以继续监听下一包数据
 */
void HAL_UARTEx_RxEventCallback(UART_HandleTypeDef *huart, uint16_t Size)
{
    if (huart->Instance == USART1)
    {
        g_uart_rec_len = Size;
        g_uart_rec_full_len += g_uart_rec_len;
        g_uart_rx_finish = 1;
        g_last_receive_time = HAL_GetTick();

        // [修复] 如果主循环正在处理上一包数据(Flash写入期间)，
        //        暂不重启接收，避免ISR向缓冲区写新数据破坏正在读取的旧数据。
        //        主循环处理完后会负责重启接收。
        if (!g_busy_processing)
        {
            HAL_UARTEx_ReceiveToIdle_IT(&huart1, g_uart_rec_buff, BOOTLOADER_UART_REC_BUFF_LEN);
        }
    }
}

// ==================== [旧函数] Int_bootloader_jump_to_app — 原始版本 ====================
// [致命BUG说明]
// 1. 跳转前只调用了 __disable_irq()，但没有关闭 SysTick！
//    SysTick 每秒触发1000次中断，跳转后 APP 的向量表中如果没有正确的
//    SysTick_Handler → 立即 HardFault，程序崩溃。
// 2. USART1 没有复位，APP 初始化串口时会因状态残留而异常。
// 3. 栈顶地址校验条件 ((app_stack_top & 0xffff0000) != 0x20000000)
//    使用了误导性的宏名 APP_TOP_ADDR，且仅校验高16位，不够严谨。
//
// void Int_bootloader_jump_to_app(void)  ← 原函数签名
// {
//     typedef void (*pFunc)(void);
//     uint32_t app_stack_top       = *(volatile uint32_t *)(APP_START_ADDRESS);
//     uint32_t app_reset_interrupt = *(volatile uint32_t *)(APP_START_ADDRESS + 4);
//     if ((app_stack_top & 0xffff0000) != APP_TOP_ADDR)
//     { printf("stack addr error\n"); return; }
//     if (app_reset_interrupt < APP_START_ADDRESS || app_reset_interrupt > APP_END_ADDR)
//     { printf("reset interrupt addr error\n"); return; }
//     __disable_irq();
//     __set_MSP(app_stack_top);
//     SCB->VTOR = APP_START_ADDRESS;
//     pFunc jump_to_app = (pFunc)app_reset_interrupt;
//     jump_to_app();
// }
// ==================== 旧函数结束 ====================

/**
 * @brief 跳转到应用程序（修复版）
 * @details 完整的跳转前清理流程：
 *          1. 校验APP栈顶地址 → 必须在 SRAM 范围内 (0x20000000~0x20010000)
 *          2. 校验APP复位向量 → 必须在 APP Flash 范围内
 *          3. ★关闭SysTick★ → 防止跳转后触发未定义的 SysTick_Handler
 *          4. ★复位USART1★ → 清除串口状态，APP可干净初始化
 *          5. 关闭所有中断 → 防止跳转过程中被中断打断
 *          6. 设置MSP + VTOR + 跳转
 */
/**
 * @brief 显示接收进度
 * @details 只有当数据长度变化时才打印，避免频繁输出
 */
void Int_bootloader_show_progress(void)
{
    static uint32_t s_last_len = 0;  // 静态变量，记录上次打印的长度
    if (g_uart_rec_full_len != s_last_len)
    {
        printf("Received: %d bytes\n", g_uart_rec_full_len);
        s_last_len = g_uart_rec_full_len;
    }
}

/**
 * @brief 超时检测与跳转
 * @details 检测是否超过接收超时时间，若超时且已接收数据则跳转到应用程序
 * @return 1=已跳转，0=未跳转
 */
uint8_t Int_bootloader_check_timeout(void)
{
    if (g_uart_rec_full_len > 0 &&
        (HAL_GetTick() - g_last_receive_time) > RECEIVE_TIMEOUT_MS)
    {
        printf("Receive complete! Total: %d bytes\n", g_uart_rec_full_len);
        printf("Jumping to application...\n");
        HAL_Delay(500);
        Int_bootloader_jump_to_app();
        return 1;  // 已跳转
    }
    return 0;  // 未跳转
}

/**
 * @brief 跳转到应用程序（修复版）
 * @details 完整的跳转前清理流程：
 *          1. 校验APP栈顶地址 → 必须在 SRAM 范围内 (0x20000000~0x20010000)
 *          2. 校验APP复位向量 → 必须在 APP Flash 范围内
 *          3. ★关闭SysTick★ → 防止跳转后触发未定义的 SysTick_Handler
 *          4. ★复位USART1★ → 清除串口状态，APP可干净初始化
 *          5. 关闭所有中断 → 防止跳转过程中被中断打断
 *          6. 设置MSP + VTOR + 跳转
 */
void Int_bootloader_jump_to_app(void)
{
    typedef void (*pFunc)(void);

    uint32_t app_stack_top = *(volatile uint32_t *)(APP_START_ADDRESS);
    uint32_t app_reset_interrupt = *(volatile uint32_t *)(APP_START_ADDRESS + 4);

    // [修复] 栈顶校验：必须落在SRAM范围内 (64KB SRAM: 0x20000000 - 0x20010000)
    if (app_stack_top < SRAM_START_ADDR || app_stack_top > SRAM_END_ADDR)
    {
        printf("Error: Invalid stack top 0x%08X\r\n", (unsigned int)app_stack_top);
        return;
    }
    // [修复] 复位向量校验：必须落在APP Flash范围内
    if (app_reset_interrupt < APP_START_ADDRESS || app_reset_interrupt >= APP_END_ADDR)
    {
        printf("Error: Invalid reset vector 0x%08X\r\n", (unsigned int)app_reset_interrupt);
        return;
    }

    printf("Jumping to APP at 0x%08X...\r\n", (unsigned int)app_reset_interrupt);
    HAL_Delay(100); // 等待串口发送完成

    // ★关键修复★ 关闭SysTick定时器，防止跳转后产生未定义中断
    SysTick->CTRL = 0;
    SysTick->LOAD = 0;
    SysTick->VAL = 0;

    // ★关键修复★ 复位USART1，让APP可以从干净状态初始化
    HAL_UART_DeInit(&huart1);

    // 关闭所有中断
    __disable_irq();

    // 设置主堆栈指针为APP栈顶
    __set_MSP(app_stack_top);

    // 重定向中断向量表到APP起始地址
    SCB->VTOR = APP_START_ADDRESS;

    // 跳转到APP复位向量
    pFunc jump_to_app = (pFunc)app_reset_interrupt;
    jump_to_app();
}
