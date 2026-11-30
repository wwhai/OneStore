# 应用与原生库开发指南

本指南对应当前实现；完整字段、格式和设计目标分别见 [应用包规范](PACKAGE_SPEC.md)、[功能需求](FUNCTIONAL_REQUIREMENTS.md) 和 [OneNB 规范](ONENB_SPEC.md)。

## 1. 应用目录

最小示例见 [demo-hello](../apps/demo-hello/)，包含 `manifest.json`、`app.lua` 和 32×32 RGB565 的 `icon.bin`。入口必须返回生命周期表：

```lua
local app = {}

function app:onStart(ctx)
    self.title = os.ui.label({text = "Hello!", x = 35, y = 30})
    os.log.print("Started " .. ctx.id)
end

function app:onStop()
    os.ui.destroy(self.title)
end

return app
```

可选回调包括 `onLoop(dt)`、`onTouch(x, y, event)`、`onKey(key)`；`dt` 单位为毫秒。键值为 `up/down/left/right/back/ok`，触摸事件为 `down/move/up`。

## 2. manifest 与权限

从 [示例 manifest](../apps/demo-hello/manifest.json) 出发，填写应用标识、版本、分类、描述、发布者、架构、权限和时间等字段。完整约束以 [应用包规范](PACKAGE_SPEC.md) 和 `validate` 的结果为准。

- 开发者 manifest 不得包含 `publisher.verified`；该字段由仓库服务端生成，只有通过签名校验的仓库数据才能显示认证标识。
- Lua `os.net.http_get` 需要在应用 `permissions` 中声明 `net`。原生库声明的每项权限也必须出现在应用 manifest 中。
- 必需组件依赖自动安装尚未实现；声明非可选依赖的应用当前会被拒绝。
- 原设计第 7.2 节中的 `verified` 和缩略 UUID 只是字段示意，不可直接作为开发者 manifest 使用。

在项目根目录运行：

```powershell
.\.venv\Scripts\python.exe tools\onepkg_cli.py validate apps\demo-hello
.\.venv\Scripts\python.exe tools\onepkg_cli.py pack-app apps\demo-hello `
  --out .temp\developer\demo-hello.onepkg
```

`validate` 检查 manifest；`pack-app` 同时打包应用文件。Python 环境和依赖安装方法见 [README](../README.md)。

## 3. Lua API

| 命名空间 | 当前接口 |
| --- | --- |
| `os.ui` | `label`、`button`、`container`、`image`、`set_text`、`set_pos(object, x, y)`、`destroy` |
| `os.timer` | `start(ms, callback, repeat)`、`cancel(id)` |
| `os.fs` | `read(path)`、`write(path, data)`；仅访问应用 `data` 目录 |
| `os.net` | `http_get(url, callback)`；回调接收 `body, error` |
| `os.log` | `print(...)` |
| `os.adc` | `read()`；需声明 `adc` 权限，返回 `millivolts, simulated`，失败为 `nil, error` |

文件读写失败返回 `nil, error`。普通 Lua 文件和单个网络响应分别限制为 64 KB、32 KB。`require` 优先查找应用 `data` 和应用目录，再查找已注册的原生模块与内置模块。

`label` 可设 `monospace=true` 使用内置 UNSCII 16 等宽 ASCII 字体（每字符 8 像素），用于网格小游戏；不用于中文文本。`set_pos` 坐标必须是 -32767 至 32767 的整数。

`os.adc.read()` 只访问宿主选择的单路输入，应用不能选择任意 GPIO。PC 默认返回 `1650, true`，表示固定模拟值；ESP32 校准读数返回 `毫伏值, false`，未配置返回 `nil, "not initialized"`，不会用模拟值或估算电压伪装成功。配置和量程限制见 [宿主 ADC](INTEGRATION.md#6-adc-电压输入)。

## 4. OneSim 工作流

在项目根目录的两个终端分别启动本地开发仓库和模拟器：

```powershell
.\.venv\Scripts\python.exe tools\onepkg_cli.py serve --root apps `
  --output .temp\developer-repo --port 18080
```

```powershell
$env:PATH = 'C:\msys64\mingw64\bin;' + $env:PATH
.\build\onesim.exe --repo http://127.0.0.1:18080 `
  --root .temp\developer-simroot --allow-unsigned
```

在商店浏览并安装 `demo-hello`，启动后可编辑隔离目录中的 `store\apps\demo-hello\app.lua`，按 `R` 重载；`Esc` 返回商店，`F1` 切换离线模式。源目录 `apps\demo-hello` 的修改不会自动写入已安装副本。要通过仓库分发修改，先提升 manifest 的 `version` 或 `build`，停止并重新运行 `serve` 生成仓库，再在模拟器商店中刷新并更新应用；服务不会自动重新打包源目录。

仓库和模拟文件系统分别使用隔离目录；`--allow-unsigned` 只用于本地仓库开发。需要加载未签名 OneNB 时，还须显式指定 `--allow-unsigned-native`。

## 5. 编写和打包 OneNB

库入口为 `esnb_main`，可选导出 `esnb_on_unload`；可编译的结构体、函数指针和 `ONENB_CALL` 定义见 [onenb.h](../core/include/onenb.h)。Windows 的 x86-64 OneNB 使用 ELF System V 调用约定。

应用按 `libs/<arch>/` 放置库文件，支持 `xtensa`、`riscv32` 和 `x86_64`。`build` 默认 Xtensa 编译器针对 ESP32-S3；为 ESP32 构建时使用 `--cc xtensa=xtensa-esp32-elf-gcc`。OneNB 的 `xtensa` 字段不区分芯片，作者须确保指令集与目标兼容。

例如，将 `native.c` 和 `native.json` 替换为自己的源码和元数据，并使对应交叉编译器位于 PATH。示例假定源码定义了 `esnb_on_unload`；否则删除该 `--export` 参数：

```powershell
.\.venv\Scripts\python.exe tools\onepkg_cli.py build native.c `
  --arch xtensa --arch riscv32 --meta native.json `
  -I core\include --out .temp\native-output --export esnb_on_unload
```

工具自动导出 `esnb_main`。直接引用 `es_*` 时，使用 `--import` 声明 [白名单](../tools/one_api_whitelist.json) 内的符号并配置对应权限；通过 `api` 函数表调用不需要声明导入。`--sign-key` 接收外部管理的 Ed25519 PEM 私钥；已签名库运行时需要匹配的原生公钥。

库任务须主动检查 `api->task_stop_requested()`；无法及时停止时运行时保留资源并要求宿主重试。原生 Lua 栈接口仅可在受保护的 Lua 回调内使用。编译器生成了未列入白名单的 libc 辅助函数，或 ELF 重定位不受支持时，打包会明确失败；`-O2 -ffreestanding` 不能保证任意源码都可打包。

## 6. 新增示例验收

目录为 [秒表](../apps/demo-stopwatch/)、[串口文本](../apps/demo-serial-text/)、[贪吃蛇](../apps/demo-snake/)、[上100层](../apps/demo-climb/) 和 [电压](../apps/demo-voltage/)。游戏面向 320×240 显示；OneSim 支持方向键/WASD、空格/回车以及屏幕按钮。两个游戏单次循环最多推进 250 ms，避免宿主长时间阻塞后立即跨越大量游戏状态。秒表使用运行时传入的实际 `dt`，并不限制为游戏的时间步长。

使用第 4 节的隔离命令启动仓库和 OneSim，刷新商店后应有六个应用（包括 Hello）。以下为**手动验收流程**，不是硬件自动测试：

1. 安装 Stopwatch，确认开始、暂停时数字行为正确，复位显示 `00:00.000`。
2. 安装 Serial Text，启动一秒后终端输出 `Hello from OneStore.`，每秒一行，结束后停止；确认键重播。自己的 UTF-8 文本放在模拟根目录的 `store\apps\demo-serial-text\data\text.txt` 后重启应用，支持 LF/CRLF。文件缺失时明确使用演示文本；空文件不会播放，其他读取错误会显示并记录，不回退到演示文本。ESP32 输出到宿主控制台日志，而非另外初始化 UART 端口。屏幕字体不覆盖所有中文字形，但日志保留原文本。
3. 安装 Snake：`@` 是蛇头、`o` 是身体、`*` 是食物；每 150 ms 移动一格。禁止直接反向，每步最多接受一次转向。撞墙/身体失败，填满 16×10 棋盘获胜；确认键或 Reset 重开。
4. 安装 Climb 100，左右键每次平移一步，角色自动弹跳；落在平台上增长楼层计数，掉出画面失败，落在第100层获胜。确认键或 Restart 重开。
5. 安装 ADC Voltage，确认 `adc` 权限。启动五秒后显示并记录 `[SIM] 1.650 V`，随后每五秒一次。ESP32 需要先由宿主配置 ADC1；成功输出为 `[ADC] x.xxx V`，失败明确输出 `ADC error: ...`。退出应用后停止采样。

周期任务由宿主轮询驱动；宿主阻塞时回调可能延迟，不补发历史采样，也不承诺硬实时精度。

自动测试 `ctest --test-dir build -R "^(lua_rt|apps)$" --output-on-failure` 在实际 Lua/LVGL 运行时中验证秒表、文本、ADC 权限/错误与 4999/5000 ms 边界、蛇的碰撞/满盘胜利及连续登上100层。文件和 ADC 使用测试依赖注入，不连接设备。

## 7. 已预装的离线设备 Demo

参考工程及构建、预装和烧录说明见 [ESP32-S3 离线屏幕商店示例](../examples/offline_lcd_demo/README.md)。

离线 Demo 在设备存储中同时预装六个应用及其仓库包，不需要 Wi-Fi。商店仍使用共享 UI 和安装流程；卸载的示例可从设备内置仓库重新安装。此模式仅用于本地演示，允许未签名的内置仓库，不代表生产认证。

关闭其他占用串口的程序，在已激活的 ESP-IDF Python 环境中运行（将 `PORT` 替换为实际串口）：

```powershell
python -m serial.tools.miniterm PORT 115200 --raw --dtr 0 --rts 0
```

- 商店：`W/A` 上一个控件，`S/D` 下一个控件，`E` 或空格确认。选择应用后，在详情页选择“运行”。
- 应用：`WASD` 传递方向键，`E` 或空格传递确认键；各应用行为见上一节。
- `B` 返回商店；`Ctrl+]` 退出电脑端串口终端，不停止设备。
- 输入会立即发送，不需要回车；固件忽略 CR/LF。原 Hello 示例只有点击回调，没有方向/确认键回调，串口确认键不会操作其计数按钮。
- ADC 默认禁用，电压示例会输出 `ADC error: not initialized`；实际采样须先确定接线并配置宿主 ADC，不能将 PC 模拟值作为设备测量值。

当前小屏 Demo 在 PAL 显示适配中对共享 320×240 画面做 2×2 RGB565 平均缩小；应用脚本和共享商店 UI 不作设备专用分叉。
