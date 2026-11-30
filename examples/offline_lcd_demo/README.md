# ESP32-S3 离线屏幕商店示例

这是一个独立的 ESP-IDF 宿主工程，保留了之前烧录到 ESP32-S3 的离线商店 Demo。它与同级的 [无屏串口 CLI 示例](../host_demo/)相互独立，也不需要 Wi-Fi。项目使用共享 OneStore 核心、Lua 运行时和商店 UI；设备显示与串口按键适配放在本目录中。

此示例仅供本地演示：内置仓库未签名，允许未签名仓库不适用于生产。显示驱动针对下述接线和初始化序列，不能假定适用于其他屏幕或开发板。

## 功能与目录

- 预装 [apps](../../apps/) 中的六个示例：Hello、秒表、串口文本、贪吃蛇、上100层和电压。卸载后可从设备内置仓库重新安装。
- [demo.c](main/demo.c)：本地仓库读取、商店生命周期和串口按键映射；`http://onestore.demo/` 只作为本地 PAL 路由标识，不访问网络。
- [pal/lcd.c](main/pal/lcd.c)、[pal/scale.c](main/pal/scale.c)：SPI 屏初始化和画面缩放。共享 UI 使用 320×240 逻辑画面，以 2×2 RGB565 平均缩小为 160×120，居中显示在 160×128 横屏上。
- [main/main.c](main/main.c)：挂载存储、启动显示和运行商店；挂载失败不会自动格式化。
- [prepare_store.py](prepare_store.py)：根据实际打包结果生成离线仓库和预装应用目录。

## 屏幕连接

| 信号 | GPIO |
| --- | ---: |
| SCLK | 18 |
| MOSI | 17 |
| CS | 21 |
| D/C | 16 |
| RST | 15 |

SPI3、40 MHz、RGB565；MISO 未使用，背光不由此示例控制。驱动配置为 128×160 面板的横屏 160×128 模式。初始化序列来自已运行的屏幕示例，控制器型号和屏幕物理分辨率并未通过读取面板 ID 确认。**接线和供电请以实际模块规格为准**，不要将 GPIO15 同时作为独立背光控制。

## 构建和生成预装数据

需要 ESP-IDF、ESP32-S3 工具链、Python 和项目工具依赖。此前设备使用 ESP-IDF 6.1-beta1、16 MB Flash；IDF 5.x 尚未验证。先在终端激活所使用的 ESP-IDF 环境，项目 Python 环境参见 [项目 README](../../README.md#windows-模拟器)。以下命令从 OneStore 根目录运行，工作目录必须不存在，避免覆盖已有数据：

```powershell
$work = '.temp\offline-lcd-demo'
if (Test-Path -LiteralPath $work) { throw '工作目录已存在，请选择新目录' }
New-Item -ItemType Directory -Path $work | Out-Null

.\.venv\Scripts\python.exe examples\offline_lcd_demo\prepare_store.py "$work\store"
if ($LASTEXITCODE -ne 0) { throw '预装目录生成失败' }

python "$env:IDF_PATH\components\fatfs\wl_fatfsgen.py" "$work\store" `
  --output_file "$work\store-fat.bin" --partition_size 1572864 `
  --sector_size 4096 --long_name_support
if ($LASTEXITCODE -ne 0) { throw 'FAT 镜像生成失败' }

idf.py -C examples\offline_lcd_demo -B "$PWD\$work\build" `
  -DIDF_TARGET=esp32s3 "-DSDKCONFIG=$PWD\$work\sdkconfig" build
if ($LASTEXITCODE -ne 0) { throw '固件构建失败' }
```

`prepare_store.py` 拒绝已有目标目录，也不允许目标与 `apps` 源目录重叠；失败时可能留下部分生成结果，请先检查再清理。它先用仓库工具打包，再从生成的 `.onepkg` 提取应用，因此预装内容与仓库包一致。修改示例应用后需重新生成仓库和镜像，设备中的已安装副本不会自动更新。

无屏宿主的 `sdkconfig.defaults` 不受影响；本示例使用自己的 [sdkconfig.defaults](sdkconfig.defaults) 和项目提供的 [分区表](../../pal/pal_esp32/partitions_store.csv)：应用分区位于 `0x10000`，1.5 MB `store` 分区位于 `0x210000`。上面的 FAT 镜像采用 4096 字节扇区和磨损均衡布局，必须与固件配置及分区表匹配。

## 烧录前检查

**烧录会覆盖现有 bootloader、分区表、应用和整个 store 分区，原有商店应用及数据会丢失。** 不执行整片擦除，但改变分区表也可能影响已有数据的可访问性。仅在确认授权、芯片型号、Flash 容量和分区布局后操作；先备份受影响区域并安全保管，其中可能包含敏感数据。

下面是参考命令，将 `$Port` 换为实际串口、`$Backup` 换为项目外不存在的备份文件路径；保持上节的 `$work` 和 IDF 环境：

```powershell
$Port = 'COMx'
$Backup = 'C:\secure-backups\onestore-before.bin'
if (Test-Path -LiteralPath $Backup) { throw '备份文件已存在，请选择新路径' }
python -m esptool --chip esp32s3 --port $Port --baud 460800 `
  read-flash 0x0 0x390000 $Backup
if ($LASTEXITCODE -ne 0) { throw '备份失败，不要继续烧录' }

python -m esptool --chip esp32s3 --port $Port --baud 460800 write-flash `
  --flash-mode dio --flash-size 16MB --flash-freq 40m `
  0x0 "$work\build\bootloader\bootloader.bin" `
  0x8000 "$work\build\partition_table\partition-table.bin" `
  0x10000 "$work\build\onestore_device_demo.bin" `
  0x210000 "$work\store-fat.bin"
if ($LASTEXITCODE -ne 0) { throw '烧录或校验失败' }
```

示例备份范围为 `0x0` 至 `0x38ffff`，仅覆盖上述示例布局涉及的区域，并非完整 Flash 备份。其他布局须自行核对备份范围。不要向仓库提交备份、密钥或设备标识。

## 串口操作

关闭其他占用串口的程序，使用 IDF Python 环境打开终端：

```powershell
python -m serial.tools.miniterm $Port 115200 --raw --dtr 0 --rts 0
```

商店中 `W/A` 上一个控件、`S/D` 下一个控件，`E` 或空格确认；应用内 `WASD` 为方向键，`E` 或空格为确认键。`B` 返回商店，`Ctrl+]` 退出电脑端终端。输入立即发送，不需要回车。

串口文本默认播放普通演示文字；如需自己的 UTF-8 文本，可在生成 FAT 镜像前将文本放入 `$work\store\apps\demo-serial-text\data\text.txt`。默认没有配置 ADC 引脚，电压示例会输出 `ADC error: not initialized`；选择并接好安全的 ADC1 输入后，还需由宿主调用 `os_pal_esp32_configure_adc` 并检查返回值，接线要求见 [ADC 集成说明](../../docs/INTEGRATION.md#6-adc-电压输入)。原 Hello 的按钮没有按键回调，不能通过串口确认键点击。

## 验证

上次板上验收中，六个应用通过串口启动/返回，用户确认商店画面可见；真实 ADC 未接入。重新构建或修改代码后应分别验证屏幕、按键、FAT 挂载及应用运行，不要把 PC 测试当作硬件验证。

PC 测试使用隔离目录，不连接设备。先按项目 README 构建模拟器，然后从根目录运行：

```powershell
cmake --build build --target offline_lcd_demo_test
.\.venv\Scripts\python.exe -m unittest discover -s tests -p test_offline_lcd_demo.py -v
$fixture = '.temp\offline-lcd-pc-test'
if (Test-Path -LiteralPath $fixture) { throw '测试目录已存在，请选择新目录' }
.\.venv\Scripts\python.exe examples\offline_lcd_demo\prepare_store.py "$fixture\store"
.\build\offline_lcd_demo_test.exe "$PWD\$fixture"
```

测试覆盖预装目录与包一致、拒绝覆盖已有目录、RGB565 缩放、六个应用的商店启动与返回，以及离线卸载后重新安装。
