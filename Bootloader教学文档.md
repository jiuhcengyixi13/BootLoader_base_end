# STM32 Bootloader 教学文档：逐步骤运行逻辑详解

## 一、文档概述

本文档基于 **STM32F103ZET6** 平台，讲解一个**串口Bootloader**的完整运行逻辑。
该Bootloader通过串口(USART1)接收上位机发送的应用程序二进制数据，写入Flash，
并在超时后自动跳转到应用程序执行。

**代码文件：**
- `Core/Src/main.c` — 程序入口与主循环
- `MDK-ARM/interface/int_bootloader.c` — 串口接收、Flash写入、跳转核心实现
- `MDK-ARM/interface/int_bootloader.h` — 宏定义与函数声明

---

## 二、内存布局（Memory Layout）

这是理解整个Bootloader的基石。根据链接脚本(.sct)和头文件定义：

| 区域 | 起始地址 | 结束地址 | 大小 | 用途 |
|------|---------|---------|------|------|
| Bootloader Flash | `0x08000000` | `0x08003FFF` | **16 KB** | 存放Bootloader程序本身 |
| 应用程序 Flash | `0x08004000` | `0x0807FFFF` | **496 KB** | 存放上位机下载的应用程序 |
| SRAM | `0x20000000` | `0x2000FFFF` | **64 KB** | 运行时内存(栈、堆、全局变量) |

**关键宏定义**（int_bootloader.h）：

| 宏名 | 值 | 含义 |
|-----|----|------|
| APP_START_ADDRESS | 0x08004000 | 应用程序在Flash中的起始地址 |
| APP_END_ADDR | 0x08080000 | 应用程序在Flash中的结束地址 |
| SRAM_START_ADDR | 0x20000000 | SRAM起始地址(用于校验APP栈顶) |
| SRAM_END_ADDR | 0x20010000 | SRAM结束地址(64KB) |
| RECEIVE_TIMEOUT_MS | 2000 | 接收超时时间(毫秒) |
| BOOTLOADER_UART_REC_BUFF_LEN | 512 | 串口接收缓冲区大小(字节) |

> **为什么Bootloader只用16KB？** STM32F103ZET6的Flash总大小为512KB
> (0x08000000~0x0807FFFF)。Bootloader功能相对简单，16KB足够，
> 剩下的496KB全部留给应用程序。

---

## 三、整体运行流程（鸟瞰图）

```
系统上电/复位
      │
      ▼
  ① 启动文件(startup_stm32f103xe.s)
     - 设置初始堆栈指针(SP)
     - 跳转到 SystemInit() 初始化系统
     - 跳转到 main()
      │
      ▼
  ② main() 函数入口
     ├── HAL_Init()              — HAL库初始化
     ├── SystemClock_Config()    — 配置系统时钟为72MHz
     ├── MX_GPIO_Init()          — 初始化GPIO(LED等)
     ├── MX_USART1_UART_Init()   — 初始化USART1(115200-8N1)
     └── Int_bootloader_init()   — 启动串口空闲中断接收
      │
      ▼
  ③ while(1) 主循环(三大任务)
     ├── [任务1] 检测到新数据 → Flash解锁→擦除→写入→锁定→重启接收
     ├── [任务2] 数据接收进度打印(仅变化时打印)
     └── [任务3] 超时检测 → 条件满足 → 跳转到应用程序
      │
      ▼
  ④ 跳转到应用程序(Int_bootloader_jump_to_app)
     - 校验APP栈顶地址
     - 校验APP复位向量
     - 关闭SysTick + 复位USART1 + 关中断
     - 设置MSP → 设置VTOR → 跳转
```

---

## 四、全局变量速查表（所有函数的共用数据）

以下全局变量是整个Bootloader的数据枢纽，在各函数间流转。理解它们等于理解了
Bootloader的一半。

| 变量名 | 类型 | 含义 | 定义位置 | 被哪些函数写入 | 被哪些函数读取 |
|-------|------|-----|---------|--------------|--------------|
| g_uart_rec_buff[512] | uint8_t[] | 串口接收数据缓冲区 | int_bootloader.c | HAL_UARTEx_RxEventCallback (ISR) | main循环, Int_flash_write_* |
| g_uart_rec_len | uint16_t | 当前这一帧接收到的数据长度 | int_bootloader.c | HAL_UARTEx_RxEventCallback (ISR) | main循环, Int_flash_erase, Int_flash_write_halfword |
| g_uart_rec_full_len | uint32_t | 累计接收到的总数据长度(修复:原uint16_t大文件会溢出) | int_bootloader.c | HAL_UARTEx_RxEventCallback (ISR) | main循环(进度打印+超时判断) |
| g_uart_rec_offset | uint32_t | 当前写入位置相对于APP_START_ADDRESS的偏移量 | int_bootloader.c | Int_flash_write_halfword | Int_flash_erase, Int_flash_write_* |
| g_last_byte_flag | uint8_t | 是否有遗留字节(0=无,1=有) | int_bootloader.c | Int_flash_write_halfword | Int_flash_erase, Int_flash_write_halfword |
| g_last_byte | uint8_t | 保存的遗留字节值 | int_bootloader.c | Int_flash_write_halfword | Int_flash_write_with_last |
| g_uart_rx_finish | uint8_t | 接收完成标志(1=有新数据待处理) | int_bootloader.c | HAL_UARTEx_RxEventCallback (ISR,置1) | main循环(清0并处理) |
| g_last_receive_time | uint32_t | 最后接收到数据的时间戳(ms) | int_bootloader.c | HAL_UARTEx_RxEventCallback (ISR) | main循环(超时判断) |
| g_busy_processing | volatile uint8_t | 主循环忙碌标志，防止ISR在Flash写入期间覆盖缓冲区 | int_bootloader.c | main循环(置1/清0) | HAL_UARTEx_RxEventCallback (ISR,条件判断) |
| g_last_erased_page | uint32_t (static) | 上一次擦除的Flash页起始地址，避免重复擦除 | int_bootloader.c | Int_flash_erase | Int_flash_erase |
| huart1 | UART_HandleTypeDef | USART1的HAL句柄 | usart.c (CubeMX生成) | MX_USART1_UART_Init | 所有涉及串口的函数 |

---

## 五、第1步：系统初始化

### 5.1 main() 函数入口

main()是整个Bootloader的入口，执行初始化并进入主循环。

**使用到的变量/宏：**

| 名称 | 含义 | 来源 |
|-----|------|------|
| g_uart_rx_finish | 接收完成标志，ISR收到数据后置1，触发主循环处理 | int_bootloader.c 定义，HAL_UARTEx_RxEventCallback 写入 |
| g_busy_processing | 忙碌标志，Flash写入期间置1，阻止ISR覆盖缓冲区 | int_bootloader.c 定义，main循环写入 |
| g_uart_rec_full_len | 累计接收总长度，用于判断是否已接收数据以及打印进度 | int_bootloader.c 定义，ISR累加 |
| g_last_receive_time | 最后接收时间戳，用于超时判断 | int_bootloader.c 定义，ISR更新 |
| g_uart_rec_buff | 串口接收缓冲区，写入前清空 | int_bootloader.c 定义，ISR写入 |
| BOOTLOADER_UART_REC_BUFF_LEN | 缓冲区大小(512)，用于memset和重启接收 | int_bootloader.h 宏定义 |
| RECEIVE_TIMEOUT_MS | 超时时间(2000ms) | int_bootloader.h 宏定义 |
| huart1 | USART1 HAL句柄，传给HAL库函数操作串口硬件 | usart.c 定义，CubeMX初始化 |
| last_len | 静态局部变量，记录上次已打印的字节数，避免重复打印相同进度 | 局部变量(static)，在main()函数内定义并初始化=0 |

**执行流程：**

```c
int main(void)
{
    // ──── 硬件初始化 ────
    HAL_Init();              // ① HAL库初始化(Flash接口、SysTick、NVIC)
    SystemClock_Config();    // ② 系统时钟→72MHz(HSE 8MHz x9 PLL)
    MX_GPIO_Init();          // ③ GPIO初始化(LED引脚等)
    MX_USART1_UART_Init();   // ④ USART1初始化(115200-8N1)
    Int_bootloader_init();   // ⑤ 启动串口空闲中断接收

    // ──── 主循环(三大任务) ────
    while (1)
    {
        // ========== 任务1：数据处理 ==========
        if (g_uart_rx_finish == 1)   // ISR通知：有新数据到了
        {
            g_busy_processing = 1;           // 锁定：ISR先别发新数据
            HAL_FLASH_Unlock();              // Flash解锁
            Int_flash_erase();               // 按需擦除页
            Int_flash_write_halfword();      // 写入数据
            HAL_FLASH_Lock();                // Flash锁定
            memset(g_uart_rec_buff, 0, BOOTLOADER_UART_REC_BUFF_LEN); // 清缓冲
            g_uart_rx_finish = 0;            // 清除标志
            HAL_UARTEx_ReceiveToIdle_IT(&huart1, g_uart_rec_buff, BOOTLOADER_UART_REC_BUFF_LEN); // 重启接收
            g_busy_processing = 0;           // 解锁：ISR可以继续收了
        }

        // ========== 任务2：进度打印 ==========
        static uint32_t last_len = 0;
        if (g_uart_rec_full_len != last_len)  // 长度变化才打印
        {
            printf("Received: %d bytes\n", g_uart_rec_full_len);
            last_len = g_uart_rec_full_len;
        }

        // ========== 任务3：超时跳转 ==========
        if (g_uart_rec_full_len > 0 &&
            (HAL_GetTick() - g_last_receive_time) > RECEIVE_TIMEOUT_MS)
        {
            printf("Receive complete! Total: %d bytes\n", g_uart_rec_full_len);
            printf("Jumping to application...\n");
            HAL_Delay(500);                    // 等串口发完
            Int_bootloader_jump_to_app();      // 跳转(只执行一次)
        }
    }
}
```

### 5.2 SystemClock_Config() — 系统时钟配置

将系统时钟配置为72MHz(STM32F103的最高主频)：

**使用到的变量/宏：**

| 名称 | 含义 | 来源 |
|-----|------|------|
| RCC_OscInitStruct | RCC振荡器配置结构体，配置HSE/PLL | 局部变量 |
| RCC_ClkInitStruct | RCC时钟树配置结构体，配置AHB/APB分频 | 局部变量 |
| FLASH_LATENCY_2 | Flash等待周期=2(72MHz必须) | HAL库定义 |

**配置链路：**
```
HSE外部晶振(8MHz) → PLL(x9倍频) → SYSCLK = 72MHz
                                        ├── AHB = 72MHz (不分频)
                                        ├── APB1 = 36MHz (2分频)
                                        └── APB2 = 72MHz (不分频)
```

### 5.3 Error_Handler() — 错误处理

```c
void Error_Handler(void)
{
    __disable_irq();   // 关闭所有中断
    while (1) { }      // 死循环，程序卡在这里
}
```

---

## 六、第2步：启动串口空闲中断

### 6.1 Int_bootloader_init() — 启动空闲中断接收

这个函数在main()末尾调用，调用后串口开始监听上位机发来的数据。

**使用到的变量/宏：**

| 名称 | 含义 | 来源 |
|-----|------|------|
| huart1 | USART1的HAL句柄，用于操作串口硬件 | usart.c定义，CubeMX生成 |
| g_uart_rec_buff | 串口接收缓冲区，HAL库自动将数据存入此处 | int_bootloader.c定义 |
| BOOTLOADER_UART_REC_BUFF_LEN | 缓冲区大小(512)，告诉HAL最多收多少字节 | int_bootloader.h宏定义 |

```c
void Int_bootloader_init(void)
{
    // ① 清除溢出标志(ORE)和空闲帧标志(IDLE)
    //    确保启动前串口状态干净，避免上一次残留标志误触发中断
    __HAL_UART_CLEAR_OREFLAG(&huart1);
    __HAL_UART_CLEAR_IDLEFLAG(&huart1);

    // ② 启动串口空闲中断接收
    //    工作模式：每收到一包数据(总线空闲)或收满512字节时触发回调
    HAL_UARTEx_ReceiveToIdle_IT(&huart1, g_uart_rec_buff, BOOTLOADER_UART_REC_BUFF_LEN);
}
```

> **什么是空闲中断？** 串口接收完一个字节后，如果数据线保持高电平(空闲)
> 超过一个字节的时间，硬件自动触发空闲中断(IDLE)。这个特性非常适合"收一包
> 处理一包"的场景——不需要预先知道数据总长度。
>
> **HAL_UARTEx_ReceiveToIdle_IT()** 是HAL库增强函数：它同时管理两个事件——
> "缓冲区满了"(512字节)和"总线空闲了"(一包结束)。无论哪个先发生，都会调用
>回调函数 HAL_UARTEx_RxEventCallback。

---

## 七、第3步：中断接收数据

### 7.1 HAL_UARTEx_RxEventCallback() — 串口空闲中断回调

当串口收到数据(总线空闲或缓冲区满)时，硬件→HAL库→调用此回调。

**使用到的变量/宏：**

| 名称 | 含义 | 来源 |
|-----|------|------|
| huart | 触发中断的UART句柄指针，函数通过它判断是哪个串口 | HAL库传入参数 |
| Size | HAL库传入的本次接收数据长度 | HAL库传入参数 |
| g_uart_rec_len | 保存本次接收长度，供主循环Flash写入时使用 | int_bootloader.c定义，本函数写入 |
| g_uart_rec_full_len | 累加总长度，用于进度显示和超时检测 | int_bootloader.c定义，本函数累加 |
| g_uart_rx_finish | 置1通知主循环处理数据 | int_bootloader.c定义，本函数置1 |
| g_last_receive_time | 更新时间戳，刷新超时计时起点 | int_bootloader.c定义，本函数更新 |
| g_busy_processing | 判断主循环是否在写Flash(忙则不重启接收) | int_bootloader.c定义，主循环写入，本函数读取 |
| huart1 | USART1句柄，重启接收时传入 | usart.c定义 |
| g_uart_rec_buff | 接收缓冲区，重启接收时传给HAL | int_bootloader.c定义 |
| BOOTLOADER_UART_REC_BUFF_LEN | 缓冲区大小(512) | int_bootloader.h宏定义 |

```c
void HAL_UARTEx_RxEventCallback(UART_HandleTypeDef *huart, uint16_t Size)
{
    // 判断是USART1触发的中断(避免多个串口互相干扰)
    if (huart->Instance == USART1)
    {
        // ① 保存本次接收数据长度
        g_uart_rec_len = Size;

        // ② 累加总接收长度
        g_uart_rec_full_len += g_uart_rec_len;

        // ③ 设置接收完成标志 → 通知主循环来处理
        g_uart_rx_finish = 1;

        // ④ 记录最后接收时间 → 给超时检测用
        g_last_receive_time = HAL_GetTick();

        // ⑤ 如果主循环不忙→立即重启接收下一包
        //    如果主循环正忙(Flash写入中)→不重启，由主循环负责重启
        //    这样可以避免ISR写入缓冲区时主循环正在读取它(数据竞争!)
        if (!g_busy_processing)
        {
            HAL_UARTEx_ReceiveToIdle_IT(&huart1, g_uart_rec_buff,
                                        BOOTLOADER_UART_REC_BUFF_LEN);
        }
    }
}
```

**数据竞争保护机制图解：**

```
场景：主循环正在把缓冲区的数据写入Flash

  时间轴           ISR线程                       主循环线程
    │              │                               │
    │              │                               │ g_busy_processing = 1
    │              │                               │ HAL_FLASH_Unlock()
    │    收到新数据│                                │ Int_flash_erase()
    │    g_uart_rx_finish=1                        │ Int_flash_write()
    │    检查busy→为1                               │ ← 读g_uart_rec_buff[]
    │    不重启接收←───★保护了缓冲区不被覆盖★       │
    │              │                               │ HAL_FLASH_Lock()
    │              │                               │ 重启接收(g_busy=0)
    │              │                               │
```

> **ISR(Interrupt Service Routine)** = 中断服务函数。当硬件的某个事件发生
> (如串口收到数据)，CPU暂停当前任务→跳转到ISR执行→执行完返回。ISR必须
> 快速执行，所以本函数只做"保存数据+设置标志"的最小操作。

---

## 八、第4步：Flash擦除

> **术语说明：** 上位机将整个应用程序(.bin文件)分成很多**小包**通过串口发送。
> 每次串口空闲中断收到的一小包称为**"当前帧"或"当前这一包"**，最多512字节。
> 整个应用程序文件称为**"整个文件/总数据"**（由g_uart_rec_full_len累计）。
>
> ```
> 整个文件(如100KB) = 第1帧(512B) + 第2帧(512B) + ... + 最后一帧(不足512B)
>                     ↑ 以下文档中提到的"本帧/当前帧/这一包"均指此类小包
> ```

### 8.1 Int_flash_erase_page() — 擦除单个Flash页

这是一个内部静态辅助函数，被 Int_flash_erase() 调用，负责擦除指定地址的页。

**使用到的变量/宏：**

| 名称 | 含义 | 来源 |
|-----|------|------|
| page_addr | 要擦除的页起始地址(由Int_flash_erase传入) | 函数参数 |
| FLASH_PAGE_SIZE | Flash页大小(STM32F103ZET6为2KB=2048) | HAL库定义 |
| need_erase | 局部标志，检测该页是否需要擦除(是否全为0xFF) | 局部变量 |
| erase_init | Flash擦除配置结构体 | 局部变量，配置后传给HAL_FLASHEx_Erase |
| page_error | 出错的页地址(擦除失败时被HAL库写入) | 局部变量，传给HAL_FLASHEx_Erase |
| addr | 循环变量，遍历页内每个字节检查是否为0xFF | 局部变量(uint32_t)，在for循环中定义 |

```c
static void Int_flash_erase_page(uint32_t page_addr)
{
    // ① 检查该页是否需要擦除
    //    遍历页内所有字节，看是否已经是0xFF(已擦除状态)
    uint8_t need_erase = 0;
    for (uint32_t addr = page_addr; addr < page_addr + FLASH_PAGE_SIZE; addr++)
    {
        if (*(volatile uint8_t *)addr != 0xFF)
        {
            need_erase = 1;   // 有非0xFF的数据→需要擦除
            break;
        }
    }

    // ② 仅在需要时擦除，省去不必要的擦除操作
    if (need_erase)
    {
        FLASH_EraseInitTypeDef erase_init;
        erase_init.TypeErase = FLASH_TYPEERASE_PAGES;   // 页擦除模式
        erase_init.Banks = FLASH_BANK_1;                // Flash Bank 1
        erase_init.PageAddress = page_addr;             // 目标页地址
        erase_init.NbPages = 1;                         // 擦除1页
        uint32_t page_error = 0;
        HAL_FLASHEx_Erase(&erase_init, &page_error);    // 执行擦除
    }
}
```

### 8.2 Int_flash_erase() — Flash擦除调度函数(修复版)

这是擦除逻辑的核心调度函数。它的任务是：**判断哪些页需要擦除，然后只擦那些
必要的页，且同一页不重复擦除。**

**使用到的变量/宏：**

| 名称 | 含义 | 来源 |
|-----|------|------|
| g_uart_rec_offset | 当前写入偏移量，计算当前这一帧数据在Flash中的起始地址 | int_bootloader.c定义，Int_flash_write_halfword更新 |
| g_uart_rec_len | 当前帧数据长度(≤512)，结合偏移量算出结束地址 | int_bootloader.c定义，ISR写入 |
| g_last_byte_flag | 遗留字节标志，如果有遗留字节则结束地址+1 | int_bootloader.c定义，Int_flash_write_halfword写入 |
| g_last_erased_page | 上次擦除的页地址，避免同一页重复擦除 | int_bootloader.c static变量，本函数更新 |
| APP_START_ADDRESS | APP起始地址(0x08004000)，作为偏移量的基地址 | int_bootloader.h宏定义 |
| FLASH_PAGE_SIZE | 页大小(2048)，用于页对齐计算 | HAL库定义 |
| start_addr | 当前这一帧在Flash中的起始地址(=APP_START_ADDRESS+offset) | 局部变量(uint32_t)，Int_flash_erase内定义 |
| end_addr | 当前这一帧在Flash中的结束地址(=start_addr+rec_len，有遗留+1) | 局部变量(uint32_t)，Int_flash_erase内定义 |
| start_page | 起始地址所在的页边界地址(=start_addr向下对齐到2KB) | 局部变量(uint32_t)，Int_flash_erase内定义 |
| end_page | 结束地址所在的页边界地址(=end_addr向下对齐到2KB) | 局部变量(uint32_t)，Int_flash_erase内定义 |

```c
void Int_flash_erase(void)
{
    // ① 计算当前这一帧数据在Flash中的起止地址
    uint32_t start_addr = APP_START_ADDRESS + g_uart_rec_offset;
    uint32_t end_addr = start_addr + g_uart_rec_len;
    if (g_last_byte_flag)
        end_addr++;          // 有遗留字节时多算1字节

    // ② 计算起止地址所在的页号(向下对齐到页边界)
    //    例如 addr=0x08004001 → page=0x08004000
    //         addr=0x08004800 → page=0x08004800
    uint32_t start_page = start_addr - (start_addr % FLASH_PAGE_SIZE);
    uint32_t end_page = end_addr - (end_addr % FLASH_PAGE_SIZE);

    // ③ 擦除起始页(如果与上次不是同一页)
    //    ★修复核心★：g_last_erased_page确保同一页只擦一次
    if (start_page != g_last_erased_page)
    {
        Int_flash_erase_page(start_page);
    }

    // ④ ★跨页处理★：当前这一帧数据(≤512B)可能正好跨越两个2KB页的边界
    //    需要额外擦除结束页(如果与起始页不同且未擦过)
    if (end_page != start_page && end_page != g_last_erased_page)
    {
        Int_flash_erase_page(end_page);
    }

    // ⑤ 记录最后擦除的页地址，供下次判断
    g_last_erased_page = end_page;
}
```

**跨页场景示意图：**

```
Flash页0 (2KB)           Flash页1 (2KB)
┌────────────────────┬────────────────────┐
│ 0x08004000         │ 0x08004800         │
│                    │                    │
│ 第1包写入 [0-511]  │                    │
│ 第2包写入 [512-    │──跨越边界!→数据写入│
│            1023]   │ 这里的地址在页1    │
│                    │                    │
│ start_page = 页0   │ end_page = 页1     │
└────────────────────┴────────────────────┘
```

> **原版Bug回顾**：原代码每收到一包都会检查地址上是否已有数据(非0xFF)，
> 发现非0xFF就擦除整页。这样第2包到达时发现第1包的数据→擦除→第1包丢失。
> 修复方案就是使用 g_last_erased_page 记录已擦除的页。

---

## 九、第5步：Flash写入

### 9.1 背景：为什么用半字(16bit)写入？

STM32F103的Flash硬件限制：
- 不能按"位"写入，最小写入单位是**半字(2字节)**
- 写入前对应的页必须已擦除(全为0xFF)
- 写入操作只能把1改为0，不能把0改为1(所以需要擦除)

写入粒度对比：

| 方式 | 速度 | 对齐要求 | 本项目是否使用 |
|-----|------|---------|:------------:|
| 字节(8bit) | 慢 | 任意地址 | ✗ |
| 半字(16bit) | 中等 | 2字节对齐 | ✓ |
| 字(32bit) | 快 | 4字节对齐 | ✗ |

### 9.2 核心难点：奇偶长度问题

**问题本质：**

```
串口是"字节流"：    0xAB | 0xCD | 0xEF | 0x12 | 0x34  (5字节→奇数)
                     ↑第一个半字?           ↑多余的字节?

Flash只能"半字写"： 0xCDAB | 0x12EF | ???   无法凑整!
```

**解决方案：遗留字节机制**
- 每次写入Flash后，如果剩下1个字节无法凑成半字→存入 g_last_byte
- 下次接收新数据时，先把遗留字节和新数据的第1个字节拼成半字
- 这样跨越两次接收的数据包也能正确拼接，不会丢数据

> **重申：** 以下"当前帧/本帧"均指**每次串口收到的一小包数据**(≤512字节)，
> **不是**整个应用程序文件。g_uart_rec_full_len 才是整个文件的累计长度。

### 9.3 Int_flash_write_halfword() — 写入调度函数

这是写入逻辑的"大脑"，根据奇偶情况决定调用哪个写入函数。

**使用到的变量/宏：**

| 名称 | 含义 | 来源 |
|-----|------|------|
| g_uart_rec_len | 当前帧数据长度，用于判断总长度奇偶性 | int_bootloader.c定义，ISR写入 |
| g_last_byte_flag | 遗留字节标志(0/1)，与rec_len一起决定总长度为奇数还是偶数 | int_bootloader.c定义，本函数写入 |
| g_last_byte | 保存的遗留字节值，有遗留时需要保存或使用 | int_bootloader.c定义，本函数写入 |
| g_uart_rec_offset | 当前Flash写入偏移量，每写完一包递增 | int_bootloader.c定义，本函数更新 |
| g_uart_rec_buff | 接收缓冲区，从中取数据写入Flash | int_bootloader.c定义，ISR写入 |
| APP_START_ADDRESS | APP起始地址，偏移量的基地址 | int_bootloader.h宏定义 |

```c
void Int_flash_write_halfword(void)
{
    // ──── 判断总长度(当前帧长度 + 遗留字节数)的奇偶性 ────
    if ((g_uart_rec_len + g_last_byte_flag) % 2 == 0)
    {
        // ═══ 情况A：总长度为偶数 ═══
        // (A1) 有遗留字节 + 当前帧奇数长度 → 拼成偶数，全部写完
        // (A2) 无遗留字节 + 当前帧偶数长度 → 直接全部写完
        if (g_last_byte_flag)
            Int_flash_write_with_last();      // 带遗留字节写入
        else
            Int_flash_write_no_last();        // 不带遗留字节写入

        g_uart_rec_offset += g_uart_rec_len + g_last_byte_flag;
        g_last_byte_flag = 0;                 // 写入完毕，清除遗留
    }
    else
    {
        // ═══ 情况B：总长度为奇数 ═══
        // (B1) 有遗留字节 + 当前帧偶数长度 → 拼成奇数，还剩1字节
        // (B2) 无遗留字节 + 当前帧奇数长度 → 直接写，还剩1字节
        if (g_last_byte_flag)
            Int_flash_write_with_last();
        else
            Int_flash_write_no_last();

        // 保存最后1个字节，留到下次拼接
        g_last_byte = g_uart_rec_buff[g_uart_rec_len - 1];
        g_uart_rec_offset += g_uart_rec_len - (g_last_byte_flag ? 0 : 1);
        g_last_byte_flag = 1;                 // 设置遗留标志
    }
}
```

**四种情形对照表（"当前帧"=UART一次收到的≤512字节小包，"总长度"=当前帧+遗留字节）：**

| 情形 | 遗留字节? | 当前帧长度 | 总长度 | 写入效果 | 处理后遗留? |
|------|:--------:|:--------:|:-----:|---------|:----------:|
| A1 | 有(1) | 奇数(如5) | 偶数(6) | 遗留拼上第1字节→写3个半字→全部写完 | 无 |
| A2 | 无 | 偶数(如4) | 偶数(4) | 直接写2个半字→全部写完 | 无 |
| B1 | 有(1) | 偶数(如4) | 奇数(5) | 遗留拼第1字节→写2个半字→剩最后1字节 | 有(1) |
| B2 | 无 | 奇数(如5) | 奇数(5) | 写2个半字→剩最后1字节 | 有(1) |

### 9.4 Int_flash_write_no_last() — 无遗留字节写入

**使用到的变量/宏：**

| 名称 | 含义 | 来源 |
|-----|------|------|
| g_uart_rec_buff | 接收缓冲区，从中以半字为单位取数据 | int_bootloader.c定义 |
| g_uart_rec_len | 当前帧长度，控制循环次数 | int_bootloader.c定义 |
| g_uart_rec_offset | 当前Flash偏移量，计算写入地址 | int_bootloader.c定义 |
| APP_START_ADDRESS | APP起始地址，偏移量基址 | int_bootloader.h宏定义 |
| i | 循环变量，以2为步长遍历接收缓冲区，每次处理一个半字(2字节) | 局部变量(uint16_t)，在for循环中定义 |
| flash_addr | 当前半字要写入的Flash实际地址(=APP_START_ADDRESS+偏移+i) | 局部变量(uint32_t)，在for循环内定义 |
| data16 | 拼接后的16位半字数据，传递给HAL_FLASH_Program写入Flash | 局部变量(uint16_t)，在for循环内定义 |

```c
void Int_flash_write_no_last(void)
{
    for (uint16_t i = 0; i < g_uart_rec_len; i += 2)
    {
        uint32_t flash_addr = APP_START_ADDRESS + i + g_uart_rec_offset;
        // 小端序拼接：高字节=下一个字节，低字节=当前字节
        uint16_t data16 = (uint16_t)(g_uart_rec_buff[i+1] << 8 | g_uart_rec_buff[i]);
        HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, flash_addr, data16);
    }
}
```

**示例(当前帧6字节，无遗留)：**
```
buff = [0xAB, 0xCD, 0xEF, 0x12, 0x34, 0x56]
 i=0: (0xCD<<8 | 0xAB) = 0xCDAB → addr+0
 i=2: (0x12<<8 | 0xEF) = 0x12EF → addr+2
 i=4: (0x56<<8 | 0x34) = 0x5634 → addr+4
```

### 9.5 Int_flash_write_with_last() — 带遗留字节写入

**使用到的变量/宏：**

| 名称 | 含义 | 来源 |
|-----|------|------|
| g_last_byte | 上次遗留的1个字节，与本次第1字节拼成半字 | int_bootloader.c定义，Int_flash_write_halfword保存 |
| g_uart_rec_buff | 接收缓冲区 | int_bootloader.c定义 |
| g_uart_rec_len | 当前帧长度 | int_bootloader.c定义 |
| g_uart_rec_offset | Flash写入偏移量 | int_bootloader.c定义 |
| APP_START_ADDRESS | APP起始地址 | int_bootloader.h宏定义 |
| i | 循环变量，以2为步长遍历接收缓冲区。i==0时特殊处理(遗留+第1字节) | 局部变量(uint16_t)，在for循环中定义 |
| flash_addr | 当前半字要写入的Flash实际地址(=APP_START_ADDRESS+偏移+i) | 局部变量(uint32_t)，在for循环内定义 |
| data16 | 拼接后的16位半字数据。i==0时=(buff[0]<<8)\|last_byte，后续=(buff[i]<<8)\|buff[i-1] | 局部变量(uint16_t)，在for循环内定义 |

```c
void Int_flash_write_with_last(void)
{
    for (uint16_t i = 0; i < g_uart_rec_len; i += 2)
    {
        uint32_t flash_addr = APP_START_ADDRESS + i + g_uart_rec_offset;
        uint16_t data16;

        if (i == 0)  // 第1个半字：遗留字节 + 当前帧第1字节
        {
            data16 = (g_uart_rec_buff[i] << 8) | g_last_byte;
        }
        else  // 后续半字：当前帧的两个连续字节
        {
            data16 = (uint16_t)(g_uart_rec_buff[i-1] | g_uart_rec_buff[i] << 8);
        }
        HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, flash_addr, data16);
    }
}
```

**示例(g_last_byte=0xA0，当前帧5字节)：**
```
g_last_byte = 0xA0
buff = [0xB1, 0xC2, 0xD3, 0xE4, 0xF5]
 i=0: (0xB1<<8 | 0xA0) = 0xB1A0 → addr+0  (遗留+第1字节)
 i=2: (0xD3<<8 | 0xC2) = 0xD3C2 → addr+2
 i=4: (0xF5<<8 | 0xE4) = 0xF5E4 → addr+4
```

---

## 十、第6步：跳转到应用程序

### 10.1 Int_bootloader_jump_to_app() — 跳转函数

这是Bootloader的最终使命：校验应用程序的有效性，清理硬件状态，然后跳转。

**使用到的变量/宏：**

| 名称 | 含义 | 来源 |
|-----|------|------|
| app_stack_top | 从APP起始地址读取的第1个字(4字节)，即APP的栈顶指针(MSP初始值) | 局部变量，从APP_START_ADDRESS处读取 |
| app_reset_interrupt | 从APP起始+4读取的第2个字，即APP复位中断向量(程序入口地址) | 局部变量，从APP_START_ADDRESS+4处读取 |
| APP_START_ADDRESS | APP在Flash中的起始地址(0x08004000) | int_bootloader.h宏定义 |
| APP_END_ADDR | APP在Flash中的结束地址(0x08080000) | int_bootloader.h宏定义 |
| SRAM_START_ADDR | SRAM起始(0x20000000)，用于校验栈顶是否在合法范围内 | int_bootloader.h宏定义 |
| SRAM_END_ADDR | SRAM结束(0x20010000/64KB) | int_bootloader.h宏定义 |
| huart1 | USART1句柄，跳转前需要复位串口 | usart.c定义 |
| SCB->VTOR | 中断向量表偏移寄存器，重定向所有中断到APP的向量表 | Cortex-M3内核寄存器 |
| pFunc | 函数指针类型定义，用于指向APP的复位向量地址 | 局部类型定义(typedef)，在本函数内定义 |
| jump_to_app | 函数指针变量，装载APP复位向量地址后执行跳转调用 | 局部变量(pFunc类型)，本函数内定义并赋值=app_reset_interrupt |

```c
void Int_bootloader_jump_to_app(void)
{
    typedef void (*pFunc)(void);   // 定义函数指针类型

    // ──── Step 1-2：校验 ────
    // 读取APP的前两个32位字：向量表最开始的字是栈顶，第二个字是复位向量
    uint32_t app_stack_top = *(volatile uint32_t *)(APP_START_ADDRESS);
    uint32_t app_reset_interrupt = *(volatile uint32_t *)(APP_START_ADDRESS + 4);

    // 校验1：栈顶地址必须在SRAM范围内(0x20000000~0x20010000)
    if (app_stack_top < SRAM_START_ADDR || app_stack_top > SRAM_END_ADDR)
    {
        printf("Error: Invalid stack top 0x%08X\r\n", app_stack_top);
        return;   // 校验失败→返回主循环，不跳转
    }

    // 校验2：复位向量必须在APP Flash范围内(0x08004000~0x08080000)
    if (app_reset_interrupt < APP_START_ADDRESS || app_reset_interrupt >= APP_END_ADDR)
    {
        printf("Error: Invalid reset vector 0x%08X\r\n", app_reset_interrupt);
        return;   // 校验失败→返回主循环，不跳转
    }

    printf("Jumping to APP at 0x%08X...\r\n", app_reset_interrupt);
    HAL_Delay(100);  // 等待printf发送完毕

    // ──── Step 3：关闭SysTick定时器 ────
    // ★为什么必须关？Bootloader开启的SysTick每1ms触发一次中断。
    //   跳转后VTOR指向APP的向量表。如果APP没有实现SysTick_Handler，
    //   中断触发后CPU找不到处理函数→HardFault！
    SysTick->CTRL = 0;   // 关闭SysTick
    SysTick->LOAD = 0;   // 清空重装载值
    SysTick->VAL = 0;    // 清空当前值

    // ──── Step 4：复位USART1 ────
    // ★为什么必须复位？串口当前可能有数据正在发送(printf缓冲)，寄存器有
    //   残留状态。APP初始化串口时，这些残留会导致初始化失败或数据错乱。
    HAL_UART_DeInit(&huart1);

    // ──── Step 5：关闭所有中断 ────
    __disable_irq();

    // ──── Step 6：设置主堆栈指针(MSP)为APP的栈顶 ────
    __set_MSP(app_stack_top);

    // ──── Step 7：重定向中断向量表到APP的起始地址 ────
    SCB->VTOR = APP_START_ADDRESS;

    // ──── Step 8：跳转——执行APP的复位向量函数 ────
    pFunc jump_to_app = (pFunc)app_reset_interrupt;
    jump_to_app();  // 从这里开始，程序由APP完全控制
}
```

### 10.2 ARM Cortex-M3启动流程复习

**CPU复位时做了什么？**
```
地址0x00000000 → 读取栈顶指针(SP)  → 设置MSP
地址0x00000004 → 读取复位向量(PC)  → 跳转执行
```

**我们的跳转函数模拟了这个过程：**
```
从APP_START_ADDRESS(0x08004000)     → 读取栈顶指针 → __set_MSP()
从APP_START_ADDRESS+4(0x08004004)   → 读取复位向量 → 函数指针跳转
```

### 10.3 清理步骤的重要性(为什么少一步都不行)

| 步骤 | 不做的后果 | 原理 |
|-----|-----------|------|
| 关SysTick | HardFault崩溃 | 1ms中断一直在触发，APP的向量表可能没有对应处理函数 |
| 复USART1 | 串口无法工作 | 寄存器残留状态导致APP初始化失败 |
| 关中断 | HardFault | 跳转过程中VTOR正在切换，此时来中断→找不到向量表 |
| 设MSP | 栈溢出/崩溃 | APP可能用了不同的栈空间需求 |
| 设VTOR | 所有中断异常 | 中断来了CPU还去Bootloader的向量表找处理函数 |

### 10.4 原版Bug回顾

原版跳转函数只有4行：
```c
__disable_irq();
__set_MSP(app_stack_top);
SCB->VTOR = APP_START_ADDRESS;
jump_to_app();
```
**致命缺陷：**
1. **没有关闭SysTick** → 跳转后SysTick中断触发 → APP找不到处理函数 → HardFault
2. **没有复位USART1** → 串口状态残留 → APP初始化串口异常
3. **栈顶校验粗糙**：只检查高16位是否为0x2000，而不是完整范围0x20000000~0x20010000

---

## 十一、数据流完整时序图

```
上位机(PC)               Bootloader(STM32)
    │                          │
    │  (上电复位)              │ main()开始执行
    │                          │ → HAL_Init, Clock_Config
    │                          │ → GPIO_Init, UART_Init
    │                          │ → Int_bootloader_init() 启动接收
    │                          │
    │  发送第1包(200字节)       │
    │─────────────────────────►│  ┌── ISR ──────────────────────┐
    │                          │  │ g_uart_rec_len=200          │
    │                          │  │ g_uart_rec_full_len+=200    │
    │                          │  │ g_uart_rx_finish=1          │
    │                          │  │ g_last_receive_time=now     │
    │                          │  └─────────────────────────────┘
    │                          │
    │                          │  ┌── 主循环(Task1) ───────────┐
    │                          │  │ g_busy_processing=1         │
    │                          │  │ Flash解锁→擦除→写入200字节  │
    │                          │  │ →锁定→清缓冲→重启接收       │
    │                          │  │ offset=200, rx_finish=0     │
    │                          │  │ g_busy_processing=0         │
    │                          │  └─────────────────────────────┘
    │                          │
    │  发送第2包(512字节)       │
    │─────────────────────────►│  ┌── ISR ──────────────────────┐
    │                          │  │ g_uart_rec_len=512          │
    │                          │  │ g_uart_rec_full_len=712     │
    │                          │  └─────────────────────────────┘
    │                          │
    │                          │  ┌── 主循环(Task1) ───────────┐
    │                          │  │ 检查页:同一页→跳过擦除!    │
    │                          │  │ ★修复效果：第1包数据保留    │
    │                          │  │ 写入512字节, offset=712     │
    │                          │  └─────────────────────────────┘
    │                          │
    │  发送第3包(300字节)       │
    │─────────────────────────►│  ...写入300字节, offset=1012
    │                          │
    │                          │  ┌── 主循环(Task2) ───────────┐
    │                          │  │ Received: 1012 bytes        │
    │                          │  └─────────────────────────────┘
    │                          │
    │  (停止发送,等待2秒)       │
    │                          │  ┌── 主循环(Task3) ───────────┐
    │                          │  │ HAL_GetTick() - last_time   │
    │                          │  │ > 2000ms → 超时!            │
    │                          │  │ printf("Jumping to app...") │
    │                          │  └─────────────────────────────┘
    │                          │
    │                          │  ┌── 跳转过程 ─────────────────┐
    │                          │  │ 校验APP向量表→关闭SysTick   │
    │                          │  │ →复位USART1→关中断→设MSP   │
    │                          │  │ →设VTOR→函数指针跳转!       │
    │                          │  └─────────────────────────────┘
    │                          │
    │                          │  ★ 应用程序开始运行 ★
```

---

## 十二、常见问题与调试要点

### Q1：跳转到APP后死机(HardFault)

**最常见原因**：APP工程的链接脚本中Flash起始地址没有改为0x08004000。

**检查方法**：确认APP工程的.sct(Keil)或.ld(GCC)文件中，ROM起始地址
已改为与APP_START_ADDRESS一致(0x08004000)。

| 工具链 | 需要修改的文件 | 原始值 | 修改后 |
|-------|--------------|-------|-------|
| Keil MDK | *.sct (分散加载文件) | 0x08000000 | 0x08004000 |
| STM32CubeIDE/GCC | *.ld (链接脚本) | ORIGIN = 0x08000000 | ORIGIN = 0x08004000 |

**第二个常见原因**：APP代码中没有设置VTOR。在APP的SystemInit()或main()
最开头加上：
```c
SCB->VTOR = 0x08004000;
```

### Q2：接收大文件时进度显示异常

**现象**：接收几十KB后，打印的字节数突然变小或回零。

**原因**：g_uart_rec_full_len 原为 uint16_t(最大值65535)，大文件超过
64KB后溢出回零。同时超时检测也失效(
```c
g_uart_rec_full_len > 0  // 溢出后为0，永远不满足超时条件
```
)。

**修复**：改为 uint32_t。

### Q3：收到的数据部分丢失

| 可能原因 | 现象 | 解决方案 |
|---------|------|---------|
| 原版擦除Bug | 只有最后几包数据完整 | 使用g_last_erased_page追踪，同一页不重复擦 |
| 数据竞争 | 偶发性数据错乱 | g_busy_processing保护，Flash写入期间ISR不重启接收 |
| 波特率过高 | 丢字节 | 降低波特率，或上位机每包间加小延迟 |

### Q4：串口工具设置

| 设置项 | 推荐值 | 说明 |
|-------|-------|------|
| 波特率 | 115200 | 与MX_USART1_UART_Init配置一致 |
| 数据格式 | 二进制/HEX发送 | 不要用文本模式(会破坏二进制数据) |
| 发送文件 | .bin文件 | 不是.hex文件(需要Keil的fromelf转换) |
| 流控制 | 无 | 硬件流控制需要额外引脚，本项目未使用 |

### Q5：如何在Keil中生成.bin文件

在Keil MDK的 **Options for Target→User→After Build/Rebuild** 中添加：
```
fromelf --bin -o "$L@L.bin" "#L"
```
这样每次编译完成后自动生成.bin文件。

---

## 十三、总结：Bootloader设计模式

### 总体架构

```
┌─────────────────────────────────────────────────────────────┐
│                       Bootloader                            │
│                                                             │
│ 初始化阶段              初始化硬件、时钟、外设                 │
│ ┌──────────┐  ┌───────────┐  ┌────────┐  ┌───────────┐      │
│ │ HAL_Init │→│ClockConfig │→│GPIO_Init│→│ UART_Init │      │
│ └──────────┘  └───────────┘  └────────┘  └───────────┘      │
│                                                             │
│ 接收阶段(ISR)           中断触发，快速保存数据                 │
│ ┌───────────────────────────────────────────────────────┐   │
│ │ 保存长度→累加总长→置标志→记录时间→(不忙时)重启接收    │   │
│ └───────────────────────────────────────────────────────┘   │
│                           │                                 │
│ 处理阶段(主循环)        轮询处理Flash写入、显示进度           │
│ ┌───────────┐  ┌───────────┐  ┌──────────────────────┐      │
│ │Flash擦除  │→│Flash写入   │→│ 进度打印&超时检测     │      │
│ └───────────┘  └───────────┘  └──────────────────────┘      │
│                           │                                 │
│ 跳转阶段                清理状态，移交控制权                 │
│ ┌───────────────────────────────────────────────────────┐   │
│ │关SysTick→复UART→关中断→设MSP→设VTOR→函数指针跳转    │   │
│ └───────────────────────────────────────────────────────┘   │
└─────────────────────────────────────────────────────────────┘
```

### 核心设计模式：中断收 + 主循环处理

| 角色 | 职责 | 原则 |
|-----|------|------|
| ISR(中断) | 保存数据、更新标志、记录时间 | **做最少的事**，快速进出，不阻塞 |
| 主循环 | Flash擦写、打印、超时检测 | **做耗时的事**，可被中断打断，但保护共享数据 |
| g_busy_processing | 协调ISR和主循环对缓冲区的访问 | 谁用缓冲区谁上锁，防止数据竞争 |

### 数据保护机制

```
┌───────────────────┐          ┌───────────────────┐
│    ISR 线程       │          │    主循环线程      │
│  (硬件触发)        │          │  (while(1)轮询)    │
├───────────────────┤          ├───────────────────┤
│                   │          │                   │
│ ① 收到数据        │          │ ① 检测rx_finish   │
│ ② 写入缓冲区      │          │ ② busy=1(上锁)    │
│ ③ rx_finish=1     │   共享   │ ③ 读取缓冲区      │
│ ④ 检查busy标志    │◄────────►│ ④ 写Flash        │
│ ⑤ !busy→重启接收  │ g_uart_  │ ⑤ busy=0(解锁)    │
│    busy→不重启    │ rec_buff │ ⑥ 重启接收       │
│                   │          │                   │
└───────────────────┘          └───────────────────┘
      ↑                               ↑
      │    ┌──────────────────┐       │
      │    │  共享数据/标志    │       │
      └────┤ g_uart_rec_buff  ├───────┘
           │ g_uart_rx_finish │
           │ g_busy_processing│
           │ g_uart_rec_len   │
           │ g_uart_rec_offset│
           └──────────────────┘
```

### 用户需要自行完成的工作

| 序号 | 工作项 | 说明 |
|:---:|-------|------|
| 1 | 修改APP链接脚本 | APP工程的Flash起始地址从0x08000000改为0x08004000 |
| 2 | APP中设置VTOR | APP启动时执行SCB->VTOR = 0x08004000 |
| 3 | 生成.bin文件 | Keil配置fromelf命令，编译后自动生成 |
| 4 | 串口发送.bin | 使用SSCOM等工具，以二进制/HEX模式发送 |

---

> **文档版本**：v2.0（优化版：每个函数前增加变量来源表格）
> **适用平台**：STM32F103ZET6
> **说明**：本文档基于 BootLoder_ZET6-main 项目代码分析生成，
> 旨在帮助学习者理解STM32串口Bootloader的完整运行流程和设计思想。