# OneStore

ESP32 应用商店的开发中实现，包含共享 C 核心、Lua 5.3 运行时、SDL/LVGL 模拟器和打包工具。设计文档按主题整理于 [docs](docs/README.md)。

## 文档目录

| 文档 | 内容 |
| --- | --- |
| [docs/README.md](docs/README.md) | 文档索引、章节对应和阅读顺序 |
| [ARCHITECTURE.md](docs/ARCHITECTURE.md) | 项目定位、场景与系统架构 |
| [FUNCTIONAL_REQUIREMENTS.md](docs/FUNCTIONAL_REQUIREMENTS.md) | 各模块功能需求 |
| [ONENB_SPEC.md](docs/ONENB_SPEC.md) | OneNB 格式和生命周期规范 |
| [ONEAPI_SPEC.md](docs/ONEAPI_SPEC.md) | OneAPI 白名单契约 |
| [PACKAGE_SPEC.md](docs/PACKAGE_SPEC.md) | 应用包、manifest 和仓库元数据 |
| [ONESIM_DESIGN.md](docs/ONESIM_DESIGN.md) | OneSim 模拟器设计 |
| [QUALITY_SECURITY.md](docs/QUALITY_SECURITY.md) | 非功能需求、安全与风险 |
| [PROJECT_PLAN.md](docs/PROJECT_PLAN.md) | 规划结构、里程碑与跨平台路线 |
| [AI_PROMPTS.md](docs/AI_PROMPTS.md) | 原始 LLM 辅助开发提示词 |
| [INTEGRATION.md](docs/INTEGRATION.md) | ESP-IDF 宿主集成指南 |
| [APP_DEV.md](docs/APP_DEV.md) | Lua 应用、OneSim 和原生库开发 |
| [TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md) | 常见错误与排查 |

原始设计中的目标和规划不代表已完成；当前实现与验证限制见下方“当前状态”。

## 项目目录

| 目录 | 内容 |
| --- | --- |
| [core/](core/) | 共享核心、公开契约和 OneNB 加载器 |
| [runtime/](runtime/) | Lua 应用运行时和 API 绑定 |
| [pal/](pal/) | ESP32、SDL 和公共平台适配 |
| [sim/](sim/) | OneSim 入口和共享商店界面 |
| [ui/](ui/) | 商店 CLI |
| [tools/](tools/) | 打包、签名、格式和开发仓库工具 |
| [apps/](apps/) | 应用示例 |
| [examples/](examples/) | ESP-IDF 宿主示例 |
| [tests/](tests/) | C 单元测试与 Python 集成测试 |
| [config/](config/)、[cmake/](cmake/) | 字体、LVGL 和构建依赖配置 |
| [docs/](docs/) | 设计专题和开发指南 |

## 当前状态

- OneSim 支持分类、详情、可滚动的权限和更新信息确认、安装/更新、运行、卸载、离线切换和按键热重载；可选组件当前不会自动安装。
- Lua 支持生命周期、受限 `require`、UI、定时器、数据目录、日志、声明 `net` 权限后的异步 HTTP GET，以及声明 `adc` 权限后的模拟输入电压读取。
- 仓库支持 Ed25519 签名；包的 SHA-256 与仓库详情绑定。未签名仓库只能显式开启开发模式，不能显示认证标识。
- OneNB 已接入 Lua 运行时：加载本架构库、验签、权限及配额预检、重定位、模块注册、定时器轮询和可重试卸载；同一加载器按 UUID、版本及内容复用库。测试覆盖真实 x86-64 ELF 的签名加载、Lua 调用和重载，并将 Xtensa/RISC-V 重定位与 GNU 链接器结果比较。跨运行时的共享池和引用计数、必需组件依赖的自动安装仍未实现。
- ESP32 PAL 使用 FATFS + wear levelling；设备组件编译与模拟器相同的商店 UI。无屏宿主示例提供串口 CLI 和 Lua 运行时；[离线屏幕示例](examples/offline_lcd_demo/)针对指定 SPI 屏接线，已在一块 ESP32-S3 板上运行。通用显示驱动、HOME 实体按键和真实 ADC 仍需集成或验证。
- 安装/升级使用校验后的事务日志，启动时恢复未完成的替换并保留应用数据；文件系统本身损坏或写入未落盘时无法保证恢复。索引、详情和包 manifest 使用流式解析，详情与 manifest 上限均为 32 KiB。50 应用的 mock PAL 测试中，连续刷新超过 60 KB 的签名索引峰值为 15,266 字节，获取约 28 KB 的签名详情峰值为 17,752 字节，处理约 32 KB 的包 manifest 峰值为 16,672 字节；SDL PAL 上的 50 应用签名安装测试峰值为 16,656 字节。这些数字只统计经 PAL 分配的内存，不含任务栈、网络/文件系统和并发操作，不能证明完整的 40 KB 指标。不要将当前版本用于生产设备。
- 应用列表通过 `os_get_state` 获取数量，再逐项调用 `os_get_app(index, &app)` 获取副本；需要一致快照时应禁止并发刷新。不得并发调用 `os_deinit`。
- 契约变更及兼容影响见下方 **Contract Impact**。

## Windows 模拟器

需要 CMake、Ninja、C99 编译器、SDL2 和 Python。以下示例使用本机 MSYS2 MinGW 和 Espressif 的 CMake；其他安装路径请相应调整：

```powershell
py -3.11 -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r tools\requirements.txt
$env:PATH = 'C:\msys64\mingw64\bin;' + $env:PATH
& 'C:\Espressif\tools\cmake\4.0.3\bin\cmake.exe' -S . -B build -G Ninja `
  -DCMAKE_C_COMPILER=C:\msys64\mingw64\bin\gcc.exe `
  -DCMAKE_PREFIX_PATH=C:\msys64\mingw64
& 'C:\Espressif\tools\cmake\4.0.3\bin\cmake.exe' --build build
```

首次构建会下载固定版本及 SHA-256 的 Lua、LVGL、Monocypher；如果没有系统 libcurl，还会下载 libcurl。

在两个终端分别运行：

```powershell
.\.venv\Scripts\python.exe tools\onepkg_cli.py serve --root apps --output repo --port 8000
```

```powershell
$env:PATH = 'C:\msys64\mingw64\bin;' + $env:PATH
.\build\onesim.exe --repo http://127.0.0.1:8000 --allow-unsigned
```

默认窗口为 960×720，对应 320×240 的 3 倍缩放。Home/Esc 返回商店，R 重载当前应用，F1 切换离线模式。`--root` 指定数据目录；`--offline` 离线启动。生产仓库使用 HTTPS，并以 `--repo-key <文件>` 提供 32 字节原始 Ed25519 公钥；不要使用 `--allow-unsigned`。签名服务器使用 `serve --sign-key <私钥 PEM>`；私钥必须保存在项目外。

Windows 上替换正在读取的仓库文件时，工具会短暂重试；持续被占用仍会报错。仓库按文件更新，并非整仓原子切换，客户端可能需要重试更新期间的请求。

原生库使用独立的 `--native-key <文件>` 指定 32 字节原始 Ed25519 公钥；`--native-pool <字节数>` 设置池预算（0 或省略为 65536）。无公钥时默认拒绝所有原生库，开发环境可显式加 `--allow-unsigned-native` 接受未签名库；`--allow-unsigned` **只**影响仓库签名，不能替代原生库开关。已签名库始终要求正确的原生公钥。

方向键或 WASD 向 Lua 的 `onKey` 传递 `up/down/left/right`，空格和回车传递 `ok`；Esc 先传递 `back` 再返回商店。触摸事件为 `down/move/up`。

内置界面和示例使用 16px 字体：补充字形来自 Noto Sans SC 子集，许可见 [OFL-NotoSansSC.txt](config/OFL-NotoSansSC.txt)，其余字形回退到 LVGL 自带的 CJK 子集。两者不覆盖全部 Unicode；应用的名称和描述如使用其他字形，宿主需要扩充字体。

## Lua 应用

应用目录包含 `manifest.json`、`app.lua` 和 32×32 RGB565 `icon.bin`。入口返回包含可选 `onStart(ctx)`、`onLoop(dt)`、`onStop()`、`onTouch(x,y,event)`、`onKey(key)` 的表。可参考 [demo-hello](apps/demo-hello)。

`os.ui.label/button/container/image` 创建控件，`os.ui.set_text/set_pos/destroy` 修改控件；按钮通过 `onClick` 回调，标签可设 `monospace=true` 使用等宽 ASCII 字体。`os.timer.start(ms, callback, repeat)` 返回可由 `os.timer.cancel(id)` 取消的定时器。`os.fs.read/write` 仅访问应用的 `data/`，失败返回 `nil, error`。`os.net.http_get(url, callback)` 的回调参数是 `body, error`；manifest 必须声明 `net` 权限。声明 `adc` 权限后可用 `os.adc.read()` 获取宿主模拟输入的毫伏值和模拟标记，失败返回 `nil, error`。普通 Lua 文件和单个网络响应分别限制为 64 KB、32 KB。

```powershell
.\.venv\Scripts\python.exe tools\onepkg_cli.py validate apps\demo-hello
.\.venv\Scripts\python.exe tools\onepkg_cli.py pack-app apps\demo-hello --out demo-hello.onepkg
```

### 商店示例

| 应用 | 内容与操作 |
| --- | --- |
| [Stopwatch](apps/demo-stopwatch/) | 秒表；确认键开始/暂停，下方向键复位，也支持屏幕按钮 |
| [Serial Text](apps/demo-serial-text/) | 每秒向宿主日志输出一行；使用普通演示文本或应用数据目录中的 `text.txt`，不附歌曲歌词 |
| [Snake](apps/demo-snake/) | 贪吃蛇；方向键或按钮移动，撞墙/身体失败，填满棋盘获胜，确认键重开 |
| [Climb 100](apps/demo-climb/) | 上100层；自动弹跳，左右移动，掉出画面失败，登上100层获胜 |
| [ADC Voltage](apps/demo-voltage/) | 五秒后首次采样，此后每五秒显示并输出电压；ESP32 读取宿主选择的 ADC1，PC 明确显示 `[SIM]` |

上述应用与 Hello 示例一起由 `serve --root apps` 自动加入商店，共六个条目。修改源应用后需要重新生成仓库；正在运行的仓库服务不会自动打包。用法及隔离验收命令见 [APP_DEV](docs/APP_DEV.md#6-新增示例验收)。

### OneNB

应用将各架构的 `.onenb` 放在 `libs\<arch>\`；启动时按文件名排序加载当前 PAL 架构的库，最多 32 个，每个文件最多 4 MiB。库权限必须逐项出现在应用 manifest 中，`provides_lua` 非空时允许注册 Lua 模块；同名模块由不同库注册会被拒绝。库可通过 `api->lua_*` 在其受保护的 Lua 回调内操作栈；定时器、工作任务及卸载回调不得操作 Lua 栈。`require` 优先读取应用 `data` 和应用目录中的 Lua 模块，再查已注册的原生模块和内置模块。

`onepkg_cli.py build` 编译并打包 C 源码，每个架构生成 `输出目录\<arch>\<源文件名>.onenb`。例如，将下面的文件名替换为库源码和元数据，并确保 ESP 交叉编译器在 PATH 中：

```powershell
.\.venv\Scripts\python.exe tools\onepkg_cli.py build native.c --arch xtensa --arch riscv32 `
  --meta native.json -I core\include --out native-output --export esnb_on_unload
```

使用 `--cc xtensa=编译器路径` 或 `--cc riscv32=编译器路径` 可覆盖默认编译器；多次指定 `--export` 声明需要导出的函数。Xtensa 默认编译器针对 ESP32-S3；为 ESP32 构建时应选择 `xtensa-esp32-elf-gcc`。OneNB 的 `xtensa` 架构字段不区分芯片，加载器不会检查处理器指令集，库作者须确保与目标芯片兼容。直接引用 `es_*` 符号时，还须用 `--import` 声明白名单符号并在元数据中声明相应权限；通过 `api` 函数表调用不需要声明导入。`build` 默认使用 `-O2 -ffreestanding`，但编译器仍可能生成 `memcpy` 等不在白名单中的辅助调用，此时打包会失败，需调整源码或编译方式。也可自行编译 ELF 对象后用 `pack-lib`；不支持的重定位会明确报错，不保证任意 C 源码或编译选项都能打包。

默认池按每个加载器独立统计，不是全局物理内存池：每库预留 `ram_required + heap_quota`，不包括代码、只读数据和加载器元数据。`mem_Nk` 配额为 N KiB，仅声明 `mem` 时为 8 KiB；多项 `mem_Nk` 会被拒绝。任务栈总预算为 `ram_required - data - bss`。原生任务须主动检查 `api->task_stop_requested()` 并退出；停止超时返回 `OS_ERR_BUSY`，宿主必须稍后重试 `os_rt_stop` 或 `os_rt_destroy`，不可释放仍在执行的代码。

宿主创建运行时后、启动应用前，须显式调用 `os_rt_configure_native(runtime, config.native_public_key, config.allow_unsigned_native, config.native_pool_bytes)`；`os_init` 不会自动配置用户提供的运行时回调。默认 SDL PAL 提供 GPIO mock 和 HTTP GET；ESP PAL 的 GPIO/I2C/SPI/UART、MQTT 等硬件接口由宿主注入，未提供的操作返回 `OS_ERR_UNSUPPORTED`。原生 HTTP 调用及响应回调在调用任务上同步执行。签名和权限检查不构成原生代码的硬件隔离。

## ESP-IDF

示例工程位于 [examples/host_demo](examples/host_demo)，默认分区表支持 4 MB Flash。需要开启 FATFS 长文件名及 UTF-8，示例的 `sdkconfig.defaults` 已配置。挂载失败时**默认不格式化**；仅在确认可以清空分区后，才通过 `menuconfig` 的 `OneStore example` 显式开启格式化。设置 Wi-Fi、仓库 URL 和仓库公钥；原生库另设 64 个十六进制字符的公钥和池大小，仓库及原生库各自的免签开关仅用于开发。

本机探测到工具目录 `C:\Espressif` 和源码 `C:\esp\v6.1-beta1\esp-idf`；已用该版本交叉构建 `esp32`、`esp32s3` 和 `esp32c3` 示例，但尚未验证需求中的 ESP-IDF 5.x 或真实硬件。安装对应 IDF Python 环境后：

```powershell
$env:IDF_TOOLS_PATH = 'C:\Espressif'
. 'C:\esp\v6.1-beta1\esp-idf\export.ps1'
Set-Location examples\host_demo
idf.py menuconfig
idf.py build
```

设备上的 LVGL 显示/输入驱动必须由宿主按板卡提供；共享界面通过 `store_ui.h` 中的 `onesim_store_create/show/poll` 接入，并需在同一 UI 任务调用 Lua 运行时、`os_poll`、界面轮询及 LVGL。示例的串口 CLI 支持 `store list`、`store detail <id>`、`store download <id>`、`store run <id>` 和 `store uninstall <id>`；安装与卸载须输入 `yes` 确认或 `no` 取消。无屏运行使用虚拟 LVGL 显示，不会驱动实际屏幕。宿主可通过 `store_cli.h` 接入命令处理器，并须在同一任务调用命令和 `os_poll`，在 `os_deinit` 前销毁 CLI。当前 CLI 的安装和卸载同步执行，执行期间 Lua 回调会暂停，不适用于有实时性要求的应用。

ESP-IDF 配置不提供可执行堆时，设备 PAL 会拒绝可执行内存分配并记录错误；不会将普通数据堆伪装成可执行内存。设备 PAL 使用 32 位对齐写入，并在支持 IPC 的多核配置中同步各核指令流；实际硬件运行仍未验证。

安装事务恢复失败时 `os_init` 返回错误并保留日志和备份，不会自动格式化或删除备份。恢复依赖底层文件系统正确完成已报告成功的写入和重命名；FATFS 和磨损均衡不能保证任意时刻断电不会损坏文件系统，真实硬件断电测试仍未完成。

## 测试

```powershell
$env:PATH = 'C:\msys64\mingw64\bin;' + $env:PATH
& 'C:\Espressif\tools\cmake\4.0.3\bin\ctest.exe' --test-dir build --output-on-failure
$env:ONESTORE_INTEGRATION_EXE = (Resolve-Path build\integration_harness.exe).Path
$env:ONESTORE_SIM_INTEGRATION_EXE = (Resolve-Path build\onesim_integration_harness.exe).Path
$env:ONESTORE_SIM_EXE = (Resolve-Path build\onesim.exe).Path
$env:ONESTORE_WSL_DISTRO = 'Ubuntu-24.04' # 按本机发行版调整
.\.venv\Scripts\python.exe -m unittest discover -s tests -p test_tools.py -v
```

Windows 的 x86-64 测试默认使用 WSL 内的 ELF GCC；Linux 使用 `cc`。也可在任意平台通过 `ONESTORE_X86_ELF_CC` 指定 ELF 编译器，并通过 `ONESTORE_X86_ELF_CC_ARGS` 指定额外参数，例如 Zig 的 `cc -target x86_64-linux-gnu -fno-sanitize=undefined`。将 ESP32、ESP32-S3 Xtensa 和 RISC-V 编译器及对应链接器加入 PATH 后，测试会比较实际 ELF 重定位与 GNU 链接结果。

## Contract Impact

- 本次示例新增 PAL 回调 `adc_read_mv(int *millivolts, bool *simulated)` 和宿主配置函数 `os_pal_esp32_configure_adc(int gpio)`；SDL/ESP32 两端已实现，自定义 PAL 应重新编译并提供该回调，否则 Lua ADC 返回不支持。新增 Lua `os.adc.read()`、`os.ui.set_pos()` 与标签 `monospace` 选项；ADC 使用 manifest 既有自由字符串权限中的 `adc`。未修改 manifest/index/detail 结构、`os_store.h`、OneNB 布局、OneAPI 白名单或 ABI 版本；已有应用及 OneNB 无需重新打包，新 ADC 示例需要本次运行时。宿主、测试及应用/集成文档已同步。
- `os_state_t.apps` 已移除，应用列表改用 `os_get_app`。`os_config_t.stop`、`os_stop`、`os_deinit`、`os_rt_stop` 和 `os_rt_destroy` 返回错误码；`os_config_t.launch` 返回 `OS_ERR_BUSY` 表示启动失败但资源仍存活，商店会保留该应用并在卸载、更新或关闭前重试停止。
- 自定义 PAL 在使用签名仓库时须同时提供 `ed25519_verify` 和 `ed25519_verify_stream`；原生任务生命周期需要 `task_create_tracked`、`task_request_stop`、`task_stop_requested`、`task_join`，并须复用默认 PAL 的 `thread_context_get/set`。映像装载还需 `mem_write_exec`；x86-64 可提供 `mem_alloc_exec_near` 使代码靠近数据，不可安全重定位时会拒绝加载。SDL 和 ESP32 实现已同步；ESP32 硬件及 IDF 5.x 行为未验证。
- `os_rt_unregister_module` 现在返回错误码；注销后先前保留的 Lua 闭包会失效。所有加载、调用、轮询和卸载须在同一运行时任务串行执行。
- 按第 5、6 章冻结声明，OneNB 文件布局版本仍为 1，但 OneAPI ABI 已升级为 2：新增架构指令重定位、Lua 栈 API 和协作式停止查询，并明确 x86-64 ELF 使用 System V 调用约定；`one_lua_module_t.func`、OneAPI 函数指针以及任务和 HTTP 回调使用 `ONENB_CALL`。ABI 1 的库必须重新编译、打包；仓库只有测试用原生库源码，无法枚举外部分发库。新增 x86-64 `ABS64` 重定位（类型 11），旧的 ABI 2 读取器可能拒绝使用它的库。Windows x64 的编译器不支持 System V 调用约定时必须拒绝执行；Windows MinGW Lua 使用非 SEH setjmp，Windows Clang 的可变参数桥接不受支持。`R_X86_64_32S` 不能安全表示为 `ABS32`，打包器会明确拒绝。
- 原生日志不支持宽字符和位置参数格式；原生硬件接口需由宿主提供。卸载使用协作式停止而非强杀，失败后资源保留以便重试。
