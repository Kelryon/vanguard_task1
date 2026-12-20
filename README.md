# vanguard_task1 — STM32F103C8T6 + FreeRTOS 串口接收与解析

Vanguard 战队考核任务 **Task1** 工程：在 STM32F103C8T6 上使用 STM32CubeMX 生成 HAL 骨架并运行 FreeRTOS。

当前工程同时完成了任务要求一和任务要求二：

- **周期任务**：LED 任务每 500 ms 翻转一次 PA7，并统计、打印相邻两次翻转的 tick / 毫秒间隔；
- **事件任务**：USART2 通过 DMA 接收上位机下发的 20 字节电机反馈帧，DMA 接收回调只负责把数据送入队列，由专门的 `vMotorEventTask` 完成帧格式检查、CRC16 校验、解析 `speed / position / current` 并更新全局变量，最后把三个值按小数格式发回串口。

---

## 仓库与提交

| 项目 | 内容 |
| --- | --- |
| 仓库地址 | https://github.com/Kelryon/vanguard_task1 |
| 默认分支 | `main` |
| 工程目录 | `vanguard_task1/`（仓库根目录下的同名子目录，`.project` 在这一层） |
| README 要求 | 按任务提交要求，使用树状结构说明工程目录，并说明问题、功能、安装、使用和输入输出示例 |

---

## 硬件与工具链

| 项目 | 配置 |
| --- | --- |
| MCU | STM32F103C8T6（Cortex-M3，64 KB Flash / 20 KB SRAM，LQFP48） |
| 板卡 | 自定义板（CubeMX 中 `board=custom`） |
| 外部晶振 | HSE 8 MHz（PD0 / PD1） |
| 系统主频 | 72 MHz（HSE 8 MHz × PLL9，AHB 72 / APB1 36 / APB2 72） |
| RTOS | FreeRTOS Kernel V11.1.0，`heap_4`，抢占式调度 |
| 生成工具 | STM32CubeMX 6.15.0，固件包 STM32Cube FW_F1 V1.8.7 |
| 工具链 | STM32CubeIDE / MCU ARM GCC（工程已开启 `-u _printf_float`） |
| 调试接口 | SWD（PA13 = SWDIO，PA14 = SWCLK） |
| 串口 | USART2，PA2 = TX / PA3 = RX，115200 8-N-1 |
| 串口接收方式 | DMA1 Channel6，外设到内存，Normal 模式，每次固定 20 字节 |

---

## 1. 项目解决什么问题

1. **周期任务与事件任务的拆分**：LED 每 500 ms 翻转属于周期任务；串口数据什么时候来不确定，属于事件任务。用 FreeRTOS 任务 + 消息队列把这两类工作分开，事件任务没有消息时阻塞在 `xQueueReceive()`，不占用 CPU。
2. **中断不做耗时业务**：DMA 收满 20 字节后进入 `HAL_UART_RxCpltCallback()`，回调中只做「拷贝数据副本 → 入队 → 重新挂 DMA」，不解析协议、不算 CRC、不改全局变量，避免拉长中断。
3. **HAL 与 FreeRTOS 的时基冲突**：HAL 时基从 SysTick 改由 TIM4 提供 1 ms 中断，SysTick 完整交给 FreeRTOS 内核调度。
4. **固定帧头/帧尾 + 可变数据**：协议帧为 `AA 55 | 01 | 0C | speed | position | current | CRC_L CRC_H | 0D 0A`，三个 `float` 为小端顺序，CRC16 只覆盖前 16 字节、低字节在前。

---

## 2. 主要功能

| 功能 | 代码位置 | 说明 |
| --- | --- | --- |
| 72 MHz 时钟初始化 | `Core/Src/main.c` → `SystemClock_Config()` | HSE 8 MHz 经 PLL×9 → 72 MHz，Flash 等待周期 2 |
| HAL 时基迁移到 TIM4 | `Core/Src/stm32f1xx_hal_timebase_tim.c` + `Core/Src/stm32f1xx_it.c` | TIM4 产生 1 ms 中断，`TIM4_IRQHandler()` → `HAL_TIM_IRQHandler()` → `HAL_IncTick()` |
| FreeRTOS 启动 | `Core/Src/main.c` → `USER CODE BEGIN 2` | 创建互斥量、LED 周期任务、队列与第一次 DMA 接收，再创建串口事件任务并启动调度器 |
| LED 周期任务 | `Core/Src/main.c` → `vLEDTask()` | 每 500 ms 翻转 PA7，测量并打印 `delta_t = <ms> ms` |
| 串口互斥发送 | `Core/Src/main.c` → `Print()` + `xMutex1` | LED 任务和串口事件任务共用 USART2，发送前 `xSemaphoreTake()` 加锁，发送后释放，避免两行文本交叉 |
| USART2 + DMA 接收初始化 | `Core/Src/usart.c` + `Core/Src/dma.c` | 115200 8-N-1；PA2 复用推挽输出、PA3 浮空输入；USART2_RX 绑定 DMA1_Channel6；`MX_DMA_Init()` 打开 DMA1 时钟并使能 DMA1_Channel6 中断（抢占优先级 6） |
| 队列与 DMA 启动 | `Core/Src/main.c` → `MotorData_Init()` | `xQueueCreate(6, sizeof(RxPacket))` 创建 6 帧深度的队列；`HAL_UART_Receive_DMA(&huart2, rx_buf, 20)` 启动第一次接收 |
| DMA 接收完成回调 | `Core/Src/main.c` → `HAL_UART_RxCpltCallback()` | 只处理 USART2：把 `rx_buf` 的 20 字节拷进 `RxPacket`，`xQueueSendFromISR()` 入队（队列满则 `g_motor_rx_drop++`），随后重新挂 DMA，并用 `portYIELD_FROM_ISR(woken)` 触发任务切换 |
| 帧校验与解析 | `Core/Src/main.c` → `parse_frame()` | 检查帧头 `AA 55`、命令 `01`、长度 `0C`、帧尾 `0D 0A`；调用 `get_CRC16_check_sum(frame, 16, CRC16_INIT)` 计算前 16 字节 CRC16，与 `frame[16] | frame[17]<<8` 比较；通过后用 `memcpy` 把偏移 4/8/12 的 4 字节分别还原为 `speed / position / current` |
| 串口事件任务 | `Core/Src/main.c` → `vMotorEventTask()` | 阻塞等待 `xQueueReceive()`；解析失败 `g_motor_rx_bad++`；成功后在 `taskENTER_CRITICAL()` / `taskEXIT_CRITICAL()` 中整体更新全局 `g_motor`，`g_motor_rx_ok++`，再调用 `send_values()` 把三个值发回上位机 |
| 小数格式回发 | `Core/Src/main.c` → `send_values()` | 用 `sprintf` 的 `%.1f` 格式拼出 `speed` / `position` / `current` 文本，加锁后通过 `Print()` 发送；工程已开启 `-u _printf_float` 支持 newlib-nano 浮点格式化 |
| CRC8 / CRC16 库 | `Lib/Src/CRC8_CRC16.c` + `Lib/Inc/CRC8_CRC16.h` | DJI 官方 CRC 查表库；当前工程用到 `get_CRC16_check_sum()` 和 `CRC16_INIT`，CRC8 函数保留未调用 |
| GPIO 初始化 | `Core/Src/gpio.c` → `MX_GPIO_Init()` | PA6（蓝）、PA7（绿）、PB0（红）推挽输出、无上下拉、低速，上电默认输出低 |
| 调试计数器 | `Core/Src/main.c` | `g_motor_rx_ok` 解析成功帧数、`g_motor_rx_bad` 校验失败帧数、`g_motor_rx_drop` 队列满丢帧数，可在调试器 Live Expressions 中观察 |

### FreeRTOS 关键配置（`Core/Inc/FreeRTOSConfig.h`）

| 宏 | 值 | 含义 |
| --- | --- | --- |
| `configCPU_CLOCK_HZ` | 72 000 000 | 内核时钟 |
| `configTICK_RATE_HZ` | 1000 | 1 tick = 1 ms，`pdMS_TO_TICKS(500)` = 500 |
| `configMAX_PRIORITIES` | 5 | 可用优先级 0–4；LED 任务优先级 1，串口事件任务优先级 2 |
| `configMINIMAL_STACK_SIZE` | 128 words | 512 B |
| `configTOTAL_HEAP_SIZE` | 4096 B | FreeRTOS 堆大小（`heap_4`） |
| `configUSE_PREEMPTION` | 1 | 抢占式调度 |
| `configUSE_TIMERS` | 1 | 启用软件定时器任务 |
| `configMAX_SYSCALL_INTERRUPT_PRIORITY` | `5 << 4` | 优先级数值 ≥ 5 的中断才允许调用 FreeRTOS API；DMA 中断优先级为 6，满足要求 |
| `configCHECK_FOR_STACK_OVERFLOW` | 0 | 栈溢出检测关闭，压测时可改为 2 |

> 中断向量使用 Direct Routing：启动文件中的 SVC / PendSV / SysTick 直接指向 `FreeRTOS/Src/port.c` 的 `vPortSVCHandler` / `xPortPendSVHandler` / `xPortSysTickHandler`；`stm32f1xx_it.c` 中的空 `SysTick_Handler()` 不会参与调度。

### 目录结构

```
vanguard_task1/                          # 仓库根（README 与 .gitignore 在这一层）
├── .gitignore                           # 排除 Debug/Release 构建产物与二进制文件
├── README.md                            # 仓库说明（本文件）
└── vanguard_task1/                      # CubeIDE 工程根（.project 在这一层）
    ├── .cproject / .project             # CubeIDE 工程与编译配置
    ├── .mxproject                       # CubeMX 生成记录
    ├── .settings/                       # Eclipse 工程设置
    ├── STM32F103C8TX_FLASH.ld           # 链接脚本
    ├── vanguard_task1.ioc               # CubeMX 工程配置
    ├── vanguard_task1 Debug.launch      # CubeIDE 调试启动配置
    ├── Core/
    │   ├── Inc/
    │   │   ├── dma.h                    # DMA 初始化声明
    │   │   ├── FreeRTOSConfig.h         # 内核配置（tick 1000 Hz、堆 4 KB）
    │   │   ├── gpio.h                   # GPIO 初始化声明
    │   │   ├── main.h                   # LED 引脚宏定义
    │   │   ├── stm32f1xx_hal_conf.h
    │   │   ├── stm32f1xx_it.h
    │   │   └── usart.h                  # extern huart2
    │   ├── Src/
    │   │   ├── main.c                   # 全部用户逻辑：任务、队列、DMA 回调、解析与回发
    │   │   ├── dma.c                    # DMA1 时钟与 DMA1_Channel6 中断配置
    │   │   ├── gpio.c                   # PA6 / PA7 / PB0 LED 引脚初始化
    │   │   ├── usart.c                  # USART2 与 DMA1_Channel6 配置（115200 8-N-1）
    │   │   ├── stm32f1xx_hal_timebase_tim.c  # TIM4 1 ms HAL 时基
    │   │   ├── stm32f1xx_it.c           # DMA1_Channel6 / TIM4 中断入口
    │   │   ├── stm32f1xx_hal_msp.c
    │   │   ├── system_stm32f1xx.c
    │   │   └── syscalls.c / sysmem.c
    │   └── Startup/startup_stm32f103c8tx.s  # 启动文件与向量表
    ├── Drivers/                         # CMSIS + STM32F1xx HAL 驱动
    ├── FreeRTOS/
    │   ├── Inc/                         # 内核头文件
    │   └── Src/                         # tasks.c / queue.c / port.c / heap_4.c 等
    └── Lib/
        ├── Inc/CRC8_CRC16.h             # CRC8 / CRC16 库头文件（含 CRC16_INIT 导出）
        └── Src/CRC8_CRC16.c             # CRC8 / CRC16 查表实现
```

> `Debug/` 和 `Release/` 由 CubeIDE 编译时生成，已由 `.gitignore` 排除，不在仓库中。

---

## 3. 安装方法

### 前置条件

- **STM32CubeIDE**（工程由 CubeMX 6.15.0 生成，建议使用同期或更新版本）
- **ST-Link 驱动**（ST-Link V2 或板载 ST-Link），可选安装 STM32CubeProgrammer
- 目标板带 8 MHz HSE 晶振
- USB-TTL 模块（3.3 V 电平）用于查看串口文本

### 获取代码

```bash
git clone https://github.com/Kelryon/vanguard_task1.git
cd vanguard_task1
```

### 导入工程

1. CubeIDE 菜单 **File → Open Projects from File System…**
2. Import source 选择 **`vanguard_task1/vanguard_task1`** 目录（注意是仓库根目录下的同名子目录，`.project` 在这一层）
3. Finish，等待索引完成
4. 若提示固件包缺失：**Help → Manage Embedded Software Packages** 安装 *STM32Cube FW_F1 V1.8.7*，或允许 CubeMX 迁移到本机已有版本
5. **Project → Build Project**（Debug 配置）

> 工程 `.cproject` 中已勾选 *Use float with printf from newlib-nano (-u _printf_float)*，`sprintf("%.1f")` 可以直接输出小数；如果重新生成工程，记得在 **MCU C Linker → Miscellaneous → Linker flags** 中保留 `-u _printf_float`。
>
> 仓库里不含 `Debug/`，克隆后第一次必须自己在 CubeIDE 里编译，才会生成 `Debug/vanguard_task1.elf`。

---

## 4. 使用方法

### 接线

| 信号 | MCU 引脚 | 接到 |
| --- | --- | --- |
| 3V3 | 3.3V | ST-Link 3.3V 或独立 3.3V 供电（务必共地） |
| GND | GND | ST-Link GND、USB-TTL GND |
| SWDIO | PA13 | ST-Link SWDIO |
| SWCLK | PA14 | ST-Link SWCLK |
| 绿色 LED | PA7 | LED（代码按高电平点亮假设） |
| 蓝色 / 红色 LED | PA6 / PB0 | 本版本不使用，上电后保持低电平 |
| 串口 TX | PA2 | USB-TTL 模块 RX |
| 串口 RX | PA3 | USB-TTL 模块 TX |

### 编译与烧录

1. `Project → Build Project`，确认 0 error
2. 点击 **Debug**（或右键工程 → Debug As → STM32 C/C++ Application），使用工程自带启动配置 `vanguard_task1 Debug.launch`
3. 首次下载按提示选择 ST-Link，下载完成后点 **Resume（F8）** 让程序全速运行

### 串口设置

- 波特率 **115200**，数据位 8，无校验，1 停止位
- 接收区：**文本 / ASCII 模式**（看 `speed=...` 和 `delta_t=...`）
- 发送区：**HEX / 十六进制模式**
- **关闭“自动加回车换行 / 发送新行”**：DMA 是定长 20 字节接收，多发任何字节都会让下一帧错位
- 如果之前用文本模式误发过数据，**按一下板子复位键**后再发送，重新建立第一帧 DMA 对齐

### 上电现象

- PA7 上的绿色 LED 以 1 Hz 闪烁（亮 500 ms、灭 500 ms）
- 串口每 500 ms 输出一行周期测量文本，例如：

```text
delta_t = 500 ms
```

### 发送一帧测试数据

在串口助手的 HEX 发送框中输入 20 字节：

```text
AA 55 01 0C 00 00 C8 42 00 00 B4 42 00 00 C0 3F D3 86 0D 0A
```

发送后，串口应回发：

```text
speed=100.0 rpm
 position=90.0 °
 current=1.5 A
```

同时穿插 LED 任务的 `delta_t = ... ms` 文本，这是两个任务分时打印的正常现象。

> 注意：当前 `send_values()` 的格式串第二、三行前各有一个空格，串口实际输出如上所示；`°` 是 UTF-8 字符，串口助手需要按 UTF-8 解码才能正常显示。

### 如何修改/排查

- 修改回发格式：编辑 `Core/Src/main.c` 中 `send_values()` 的 `sprintf` 格式串；改完重新编译烧录
- 查看解析结果：在 Debug 模式的 **Live Expressions** 中添加 `g_motor.speed`、`g_motor.position`、`g_motor.current`，以及 `g_motor_rx_ok`、`g_motor_rx_bad`、`g_motor_rx_drop`
  - `g_motor_rx_ok` 增加：校验解析成功
  - `g_motor_rx_bad` 增加：收到 20 字节但帧头/帧尾/CRC 不对
  - `g_motor_rx_drop` 增加：队列满丢帧
- 修改接收队列长度：`MotorData_Init()` 中的 `xQueueCreate(6, sizeof(RxPacket))`，队列元素为 `RxPacket`（20 字节数据）
- 修改任务栈：`xTaskCreate(vMotorEventTask, "MOTOR", 256, NULL, 2, NULL)` 的 `256` 单位为 word（4 字节）；如果增加浮点格式化内容后出现异常，可加到 `384` 或 `512`，同时按需把 `configTOTAL_HEAP_SIZE` 从 `4096` 调整到 `8192`

### 当前实现边界

- DMA 为固定长度 20 字节，不搜索帧头；线路干扰或多余字节会造成错位，复位后恢复
- 当前只启用了 `DMA1_Channel6_IRQn`，没有实现 `HAL_UART_ErrorCallback()`；若后续需要处理串口溢出等错误，需在 CubeMX 中额外勾选 USART2 全局中断
- `Lib/Src/CRC8_CRC16.c` 中的 CRC8 接口当前未使用，工程只调用 `get_CRC16_check_sum()` 和 `CRC16_INIT`

---

## 5. 输入输出示例

### 输入帧格式（20 字节，小端）

| 偏移 | 字节数 | 字段 | 说明 |
| --- | --- | --- | --- |
| 0–1 | 2 | 帧头 | `AA 55` |
| 2 | 1 | 命令码 | `01` |
| 3 | 1 | 数据长度 | `0C`（12 字节） |
| 4–7 | 4 | `speed` | float32，小端 |
| 8–11 | 4 | `position` | float32，小端 |
| 12–15 | 4 | `current` | float32，小端 |
| 16 | 1 | CRC_L | CRC16 低字节 |
| 17 | 1 | CRC_H | CRC16 高字节 |
| 18–19 | 2 | 帧尾 | `0D 0A` |

CRC16 使用官方库 `get_CRC16_check_sum(frame, 16, CRC16_INIT)`：只计算偏移 0–15 共 16 字节，初值 `CRC16_INIT = 0xFFFF`，结果按低字节在前写入偏移 16、17。因为 CRC 后面还有 `0D 0A` 帧尾，不能使用 `append_CRC16_check_sum()` / `verify_CRC16_check_sum()`（它们默认 CRC 在数组最后两个字节）。

### 输入示例

```text
AA 55 01 0C 00 00 C8 42 00 00 B4 42 00 00 C0 3F D3 86 0D 0A
```

对应数值：

| 字段 | 十六进制（小端字节序） | 解析值 |
| --- | --- | --- |
| `speed` | `00 00 C8 42` | `100.0` |
| `position` | `00 00 B4 42` | `90.0` |
| `current` | `00 00 C0 3F` | `1.5` |
| CRC16 | `D3 86` | `0x86D3`（低字节先发） |

### 输出示例

解析成功后，串口文本输出（每帧一次，三条 `speed / position / current` 行；`delta_t` 行来自 LED 周期任务）：

```text
speed=100.0 rpm
 position=90.0 °
 current=1.5 A
delta_t = 500 ms
```

如果发送的帧 CRC 或帧头不正确，`g_motor_rx_bad` 会加 1，串口不会回发 `speed / position / current`。

---

## 常见问题

**发送 HEX 帧后没有回发数据**
先确认串口助手处于 **HEX 发送** 模式、发送长度正好 20 字节、关闭“发送新行”；如果之前发过文本数据，按板子复位键后重发。再检查 PA2/PA3 是否与 USB-TTL 交叉连接、是否共地。

**`speed=...` 打印为空白或 `0.0`**
确认工程已开启 `-u _printf_float`。当前 `.cproject` 已经启用；如果重新建工程，在 **MCU C Linker → Miscellaneous → Linker flags** 中添加 `-u _printf_float`。本工程中 `sprintf` 使用 `%.1f`，不加该选项 newlib-nano 不会解析浮点格式。

**`°` 显示乱码**
`main.c` 是 UTF-8 编码，`°` 以 UTF-8 字节发出；把串口助手接收编码设为 UTF-8，或者把格式串里的 `°` 改成 ASCII 文本 `deg`。

**LED 不闪、串口也没有任何输出**
优先检查 HSE 8 MHz 是否起振；`SystemClock_Config()` 中时钟配置失败会进入 `Error_Handler()` 死循环。

**一启动就卡住或任务没创建成功**
检查 `configTOTAL_HEAP_SIZE` 是否足够（当前 4096 B，队列 6 帧、两个任务和互斥量都在堆上）；可把堆调到 8192 B，并把 `configCHECK_FOR_STACK_OVERFLOW` 设为 2 排查任务栈溢出。

**导入后找不到工程或路径报错**
`.project` 在 **`vanguard_task1/vanguard_task1`** 目录中，请用 **Open Projects from File System** 选择这个内层目录，而不是仓库根目录。