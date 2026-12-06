# D 程序设计智能体与 Boost 固件

面向课程的 STM32G431CBT6 非同步 Boost 恒流恒压方案。D 接收 A 的版本化设计规格和固件参数，结合 B 的硬件接口核对，输出固件工程、验证结果和剩余联调项目。打开本仓库中的 D 目录后，可调用 [`$boost-firmware-design`](.agents/skills/boost-firmware-design/SKILL.md) 继续设计与验证。

| 入口 | 交付内容 |
| --- | --- |
| [handoff.py](handoff.py) | 核对 A 的版本、PWM、ADC 换算、PI 和保护参数。可读取 KiCad X2 ZIP 中的焊盘及网络标签 |
| [src/boost.c](src/boost.c) | 以 V/A 为误差单位的双 PI 取小控制、占空比限幅、积分抗饱和、未主导环跟踪和故障状态机 |
| [stm32/preview.c](stm32/preview.c) | STM32G431 隔离预览，配置 TIM1 内部时序、ADC1 三通道注入采样和 USART1 调试 |
| [build.py](build.py) | 主机构建及回归、ARM 交叉编译、输出哈希和验证清单 |
| [验证与交接记录](VALIDATION.md) | EXP02 焊盘核对结果、模型范围、硬件联调缺口 |
| [负载阶跃实验](experiments/README.md) | 两组已复现工况的结论、时序图和原始轨迹 |
| [个人实验记录](个人实验记录.md) | 自选负载工况、仿真预测与观察、后续实板测量 |

## 运行

在仓库根目录执行。需要 Python 3.10+ 和 Zig 0.14.1。ARM 构建需要 CMSIS Core 5.9.0 的 `CMSIS/Core/Include` 与 ST CMSIS Device G4 v1.2.5 的目录。使用已安装的 `zig`，或通过 `--zig` 指定可执行文件。[Zig 0.14.1](https://ziglang.org/download/#release-0.14.1) · [CMSIS Core 5.9.0](https://github.com/ARM-software/CMSIS_5/tree/5.9.0) · [ST CMSIS Device G4 v1.2.5](https://github.com/STMicroelectronics/cmsis-device-g4/tree/v1.2.5)

```text
python -B D/handoff.py
python -B D/handoff.py --gerber path/to/JLC_BarePCB_64x48_2L_20261119.zip
python -B -m unittest discover -s D/tests -p test_handoff.py -v
python -B D/build.py host
python -B D/build.py stm32 --cmsis-core path/to/CMSIS/Core/Include --cmsis-device path/to/cmsis-device-g4
```

`--design` 可指定与预览配置兼容的 A 交接目录，默认使用 r6。两个构建均可传 `--gerber`，将核对的焊盘编号、网络名和 ZIP 哈希记入 `result.json`。指定 `--require-power-ready` 时当前预览返回 2，上游参数或 Gerber 标签冲突时返回 1。

主机构建落在 `D/build/host/`，包含回归结果与 `averaged.csv`。ARM 构建落在 `D/build/stm32/`，包含 `boost_preview.elf`、`boost_preview.hex`、已核对的复位向量和文件哈希。

主机程序也接受 `--experiment R1 R2 R3 新轨迹.csv`，用三段自选电阻运行同一套 C 控制代码。每段持续 100 ms，终端显示各段末端的模式、电压和电流。触发保护时返回 2，并保存截至故障的轨迹。用 [个人实验记录](个人实验记录.md) 保存预测、结果和判断。

## 控制行为

上电完成时钟和外设初始化后，从 `CALIB` 读取已提供的换算系数并检查采样帧。自检通过进入 `STANDBY`。平台确认可驱动且收到显式使能后，`SOFTSTART` 从实测 Vout 抬升参考值，随后进入 `RUN`。活动期间用两路 PI 取较小占空比。软件 OVP、持续 OCP、UVLO、采样失效或硬件刹车输入均可锁存 `FAULT`。故障解除后，显式复位会回到自检，再等待新的使能。当前使用名义换算系数，保留实际标定字段。

隔离预览使用 TIM1 100 kHz 内部计数、CH4→TRGO2→ADC1 注入序列，每五帧处理一次控制状态。PA8 保持复位输入配置，TIM1 的 `CC1E`、`MOE` 与 `AOE` 均关闭。上板版本需要绑定实际板的保护链路，并验证带开关动作的 ADC 相位及延迟。USART1 为 PA9/PA10，115200 8N1。`?` 显示状态、ADC 原始码、帧数和 ADC 中断最长观测周期数。`r` 申请清除软件故障并复查。`e` 返回当前锁定状态。

状态号 `0–4` 依次对应 CALIB、STANDBY、SOFTSTART、RUN、FAULT。故障号 `0–6` 依次对应 OK、ADC 无效、OVP、OCP、UVLO、break、标定数据无效。
