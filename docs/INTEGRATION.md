# 宿主集成指南

本指南描述当前实现的接入方式；设计目标见 [功能需求](FUNCTIONAL_REQUIREMENTS.md)，实际状态和限制见 [项目 README](../README.md)。

## 1. 准备环境和组件

- ESP-IDF 示例为 [examples/host_demo](../examples/host_demo/)。其 [CMakeLists.txt](../examples/host_demo/CMakeLists.txt) 将项目根目录加入 `EXTRA_COMPONENT_DIRS`；宿主工程应以自己的路径引用该组件。
- 示例使用 [sdkconfig.defaults](../examples/host_demo/sdkconfig.defaults) 和 [分区表](../pal/pal_esp32/partitions_store.csv)：4 MB Flash、2 MB 工厂应用分区及 1.5 MB `store` FAT 分区。已有设备的分区安排须单独评估，不应直接覆盖。
- 原设计要求 ESP-IDF 5.x；当前 README 记录了 IDF 6.1-beta1 的三芯片交叉构建，IDF 5.x 和真实硬件尚未验证。
- 显示和输入驱动由宿主按板卡提供。示例使用虚拟 LVGL 显示与串口 CLI，不会驱动实际屏幕。
- 另有针对指定 SPI 屏接线的 [ESP32-S3 离线屏幕示例](../examples/offline_lcd_demo/README.md)，与无屏宿主工程相互独立。

## 2. 配置和构建示例

以下 PowerShell 命令以本机安装位置为例；其他环境须替换路径。`menuconfig` 中配置网络、仓库地址和公钥，避免将凭证或私钥写入项目。

```powershell
$env:IDF_TOOLS_PATH = 'C:\Espressif'
. 'C:\esp\v6.1-beta1\esp-idf\export.ps1'
Set-Location examples\host_demo
idf.py menuconfig
idf.py build
```

示例配置项见 [Kconfig.projbuild](../examples/host_demo/main/Kconfig.projbuild)。仓库公钥与原生库公钥分别设置为 64 个十六进制字符；两个免签选项相互独立，只适合开发环境。挂载失败时默认不格式化；格式化会清空分区数据，不应为绕过错误而开启。

## 3. 初始化顺序

完整实现见 [host_demo/main.c](../examples/host_demo/main/main.c)：

1. 初始化 NVS、网络和事件循环；调用 `os_pal_esp32_mount` 挂载 `store` 分区，检查返回值。
2. 初始化 LVGL 显示，并使用 PAL 和屏幕调用 `os_rt_create`。
3. 调用 `os_rt_configure_native`，设置原生库公钥、开发免签选项和池预算。**仅设置 `os_config_t` 不会自动配置运行时。**
4. 配置 `os_config_t` 的仓库 URL、仓库公钥、PAL、`launch`、`stop` 和 `runtime_user`，调用 `os_init` 后再调用 `os_open`。生产仓库使用 HTTPS。
5. 在同一运行时/UI 任务中调用 `os_poll`、`os_rt_loop`、`lv_timer_handler`，以及需要的商店界面或 CLI 轮询。UI 接口见 [store_ui.h](../sim/store_ui.h)，CLI 接口见 [store_cli.h](../ui/store_cli.h)。

宿主可按示例将商店的启动和停止回调转交运行时：

```c
#include "os_store.h"
#include "os_lua_rt.h"

static int host_launch(const char *id, void *user)
{
    return os_rt_start((os_lua_rt_t *)user, id);
}

static int host_stop(void *user)
{
    return os_rt_stop((os_lua_rt_t *)user);
}
```

仓库列表使用 `os_get_state` 获取数量，再逐项调用 `os_get_app`；需要一致快照时，宿主应排除并发刷新。公开签名和错误码见 [os_store.h](../core/include/os_store.h)，运行时接口见 [os_lua_rt.h](../runtime/include/os_lua_rt.h)。

## 4. 运行与关闭

无屏 CLI 支持 `store list`、`store detail <id>`、`store download <id>`、`store run <id>` 和 `store uninstall <id>`；安装与卸载需要 `yes` 或 `no` 确认。当前 CLI 的安装和卸载同步执行，期间 Lua 回调会暂停。

关闭时先销毁 CLI，再调用 `os_deinit`、`os_rt_destroy`，最后释放 LVGL 和卸载存储。停止或销毁返回错误时，相关运行时及代码资源仍需保留，宿主须稍后重试；不能强行释放仍在执行的原生任务。不要并发调用 `os_deinit`。

## 5. 安全边界

- 仓库和原生库分别验签；已签名原生库需要正确的原生公钥，仓库免签开关不能替代原生库免签开关。
- ESP32 无 MMU：签名、白名单和权限预检不能隔离已运行的原生代码。
- 默认池按加载器实例统计，不是跨运行时的全局物理池；必需组件自动安装和跨运行时引用计数尚未实现。
- 文件系统损坏、真实断电恢复、显示输入和硬件外设均需在目标板上单独验证。

## 6. ADC 电压输入

在 `menuconfig → OneStore example → ADC1 input GPIO` 中选择本板空闲的 ADC1 引脚；默认 `-1` 禁用，不假定开发板接线。宿主在启动运行时前调用 `os_pal_esp32_configure_adc(gpio)` 并检查返回码。应用声明 `adc` 权限后调用 `os.adc.read()`，只读取这一输入。

- 仅支持 ADC1，避免 ADC2/Wi-Fi 资源冲突；非法引脚或 ADC2 输入会报错。配置与读取应串行，不可与其他驱动争用 ADC1。已有 ADC 驱动的宿主可自行实现 PAL `adc_read_mv` 回调。
- 默认 PAL 每次采样创建一次 oneshot 单元与校准句柄，采样完成后释放；采用 IDF 的曲线/直线校准和 12 dB 衰减（旧版 IDF 名称为 11 dB），不以 `raw / 4095 * 3.3` 估算。没有可用校准数据时返回错误。
- 引脚允许电压与可校准量程依芯片而异，**不是所有 ESP32 都能准确测到 3.3 V**。请依据芯片数据手册接线并共地；不可直接输入 5 V 或更高电压，必要时使用合适的分压/保护电路。
- 返回值为校准后的整数毫伏及 `simulated=false`。PC 默认回调固定返回 1650 mV、`simulated=true`，示例明确显示 `[SIM]`。未配置、忙、校准不可用或读取失败均返回错误，不自动替换为模拟数据。

该接口仅扩展 PAL 与 Lua，不增加 OneAPI 白名单函数，不修改 OneNB ABI、分区表或默认 SDK 配置。ESP32 实际测量精度和外部接线仍需独立硬件验收。
