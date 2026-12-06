# D 验证与交接记录

日期 2026-12-05。上游基线 `0b2fa4e`，参数来自 `A/outputs/r6`。已提交的 r6 参数为 `conditional_review` 快照。A 后续整体验证中，SR70/SR71 因供电最坏条件证据不足而阻止正式导出。[A 整体验证](../A/docs/A-agent-validation.md)

## EXP02 制板资料核对

`JLC_BarePCB_64x48_2L_20261119.zip` 是 KiCad 10.0.6 导出的双层裸板生产包。包内有铜层、阻焊、丝印、板框及钻孔共 8 项。顶层铜 `Boost_B_EXP02-F_Cu.gtl` 的项目版本标为 `rev?`。核对读取焊盘闪点上的 Gerber X2 `.P` 与 `.N` 标签。归档 SHA-256 为 `f0c26631e832be6598ea2c4053772dbf7fa89df6c90fa2e051bc464ef6a8b136`。[Gerber X2 规范](https://www.ucamco.com/en/gerber/demo-1)

| 功能 | EXP02 的 U1 焊盘及网络 | 与 r6 候选的关系 |
| --- | --- | --- |
| PWM | 30 `/PWM_SW`，标签同时出现在 U2.6、TP2.1、R9.1 | PA8 / TIM1_CH1 一致 |
| 模拟采样 | 8 `/VOUT_SENSE`、9 `/IOUT_SENSE`、10 `/VIN_SENSE` | PA0 / PA1 / PA2 一致 |
| 串口 | 31 `/UART_TX`、32 `/UART_RX` | PA9 / PA10 一致 |
| 下载与复位 | 37 `/SWDIO`、38 `/SWCLK`、7 `/NRST` | PA13 / PA14 / PG10-NRST 一致 |
| 模拟供电 | 20 和 21 均标为 `/VDDA` | 与 VREF+、VDDA 相连的规划一致，实际参考电压待测 |

上述 9 个信号的标签及焊盘号已纳入 `handoff.py --gerber`。U1 的实际料号、分压电阻和采样增益、驱动输入的上电电平及元件装配，需要同版原理图、BOM 或实物确认。该 ZIP 没有这些源文件。

## 已验证的软件行为

| 检查 | 结果 |
| --- | --- |
| A 参数预检和 EXP02 交叉检查 | 同版本参数一致，EXP02 的 9 个信号焊盘匹配。功率放行返回 2 |
| C 控制核心主机回归 | 通过启动互锁、参考斜坡、占空比限幅、停止、UVLO、OVP、持续 OCP、硬件 break 输入、采样缺失/饱和、标定异常、故障锁存与复位、PI 抗饱和 |
| C 控制核心参与平均模型闭环 | 30 Ω → 22 Ω → 30 Ω，端点依次为 `12.0012 V → 0.4995 A → 12.0004 V`，模式依次为 CV、CC、CV |
| ARM 交叉构建 | Zig 0.14.1 生成 Cortex-M4 ELF 和 HEX，核对 Flash 向量表、初始栈指针和 Thumb 复位入口 |

平均模型用 5 V 输入、68 µH、100 µF、串联等效损耗及量化 ADC/PWM，采用一拍控制延迟。自选工况按首段电阻计算初始无 PWM 工作点。它用于核对实际 C 控制代码的趋势和模式切换。开关纹波、RC 采样链路、DCM 和故障瞬态未在这个模型中验收，板上采样延迟、纹波、效率和温升也未实测。原始轨迹由主机构建写入 `D/build/host/averaged.csv`。

## 功率上板待闭合

1. 取得 EXP02 的同版原理图和 BOM，确认装配的 MCU、分压与电流采样增益、驱动极性、参考电压、三路采样测试点和独立输入保护。用已知量完成采样标定。完成 A 的 SR70/SR71 供电证据。
2. 核实硬件 OVP/OCP 的独立阈值源与 TIM1 break。按 ST 的配置定义，PA1 可送 COMP1，PA0 可送 COMP3，但二者都可选择 DAC3_CH1，也都可选择 DAC1_CH1。两条不同阈值可评估分配至这两个不同的 DAC，仍需验证内接模式、启动稳定时间、全误差预算和硬件锁存动作。A 的 ADC 等效码不能直接作为已验证 DAC 码。[STM32G431 数据手册](https://www.st.com/resource/en/datasheet/stm32g431cb.pdf) · [RM0440](https://www.st.com/resource/en/reference_manual/rm0440-stm32g4x1-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) · [ST COMP 配置定义](https://github.com/STMicroelectronics/stm32g4xx-hal-driver/blob/master/Inc/stm32g4xx_ll_comp.h)
3. 在功率级隔离条件下检查 ADC 帧、UART 和定时器时序，分别注入受控的保护输入并确认故障锁存。带开关后重新验证采样窗口、PWM 与采样相位关系、控制最坏执行时间和环路延迟。CV 用电子负载 CC 模式，CC 用 CR 模式，在 A 声明的可控工作区内验证稳态误差及切换。

当前构建未烧录，PA8 未接入 PWM 复用，功率级输出保持锁定。Boost 的输入直通和硬件限流属于独立的硬件验证项。
