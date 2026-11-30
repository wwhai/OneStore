# OneNB 格式规范

> 本页收录原始项目设计第 5 章，保留原章节编号和正文。原文中的需求、目录、里程碑和性能数字是设计目标，不代表均已实现或验证；当前状态见 [项目 README](../README.md)。[返回文档目录](README.md)。
>
> OneNB 格式和 OneAPI 白名单受原设计第 5、6 章冻结声明约束；可编译定义见 [onenb.h](../core/include/onenb.h)。

## 5. OneNB 原生库格式规范
> ⚠️ **本章为 ABI 宪法。** 字节布局一经第三方发布库即进入变更控制：任何字段增删必须 bump `abi_version`，加载器对不匹配版本明确拒绝。
### 5.1 设计哲学
ESP32 无 MMU，原生代码一旦运行即拥有全部权限。因此本格式的目标**不是硬件级安全隔离**，而是：
1. **可校验的 ABI 约定**（签名 + 权限声明 + 头部硬校验）
2. **可重定位的代码块**（加载地址编译时未知）
3. **可卸载回收**（完整资源登记与回收协议）
4. **与 Lua 无缝桥接**（一行注册）
对比 ELF：完整 ELF 解析器 ≥10KB 且概念冗余，OneNB 解析器目标 ≤2KB、结构固定、一次线性扫描完成重定位——本质是把 ELF 的 relocatable object 精简到嵌入式运行时所需的最小集合。
### 5.2 文件布局
```
偏移        内容
─────────────────────────────────────
0x00        Header (64B, 固定)
0x40        Section Table (N × 16B)
──────────── 各 Section 数据（按此顺序）────────────
            .text     可执行代码（XTensa / RISC-V / x86_64 机器码）
            .rodata   常量（字符串、查找表）
            .data     已初始化变量
            .bss      零初始化变量声明（无数据，仅 size）
            .reloc    重定位表（8B/条）
            .exports  导出符号表
            .imports  导入符号表
            .meta     元数据 JSON
─────────────────────────────────────
            SHA-256 签名块（64B 小写十六进制 hash + 64B Ed25519 签名）
```
Section Table 固定包含 8 项，按下述 section type 的数值顺序排列；不存在的 section
以 size 0 表示。文件中所有整数为小端。签名块中的 hash 是签名块之前全部字节的
SHA-256 摘要的小写十六进制表示；Ed25519 对 32 字节原始摘要签名。开发期免签
文件的签名 64 字节全为 0，生产模式不得接受。
### 5.3 头部定义
```c
#pragma pack(push, 1)
#define ONENB_MAGIC   0x454F4E42   // 小端文件字节为 42 4e 4f 45
#define ONENB_VERSION 1
typedef enum {
    ONENB_ARCH_XTENSA  = 1,
    ONENB_ARCH_RISCV32 = 2,
    ONENB_ARCH_X86_64  = 3,     // OneSim 专用
} onenb_arch_t;
typedef enum {
    ONENB_SEC_TEXT=1, ONENB_SEC_RODATA=2, ONENB_SEC_DATA=3,
    ONENB_SEC_BSS=4,   ONENB_SEC_RELOC=5,  ONENB_SEC_EXPORTS=6,
    ONENB_SEC_IMPORTS=7, ONENB_SEC_META=8,
} onenb_sec_type_t;
// 64B 固定头，全小端，显式对齐禁止 padding
typedef struct {
    uint32_t magic;          // ONENB_MAGIC
    uint8_t  version;        // =1
    uint8_t  arch;           // onenb_arch_t，加载器硬校验
    uint8_t  abi_version;    // OneAPI ABI 版本
    uint8_t  flags;          // bit0:需malloc池 bit1:需独立任务
                             // bit2:只读XIP bit3:含Lua绑定
    uint32_t entry_offset;   // .text 内 esnb_main 偏移
    uint32_t total_size;     // 文件总长（校验）
    uint32_t ram_required;   // data+bss+栈估计，加载前预检
    uint32_t reserved[2];    // 必须0
    uint8_t  uuid[16];       // 库唯一ID（依赖/引用计数匹配）
    uint32_t build_ts;
    uint32_t reserved_tail[3]; // 必须0；使 CRC 字段位于偏移60
    uint32_t header_crc32;   // 前60字节CRC32
} onenb_header_t;
// 16B Section 表项
typedef struct {
    uint8_t  type;           // onenb_sec_type_t
    uint8_t  align_log2;     // 2^N 对齐
    uint16_t reserved;
    uint32_t file_offset;    // BSS 为 0
    uint32_t size;
    uint32_t reserved2;      // 必须0
} onenb_sec_entry_t;
```
头部和节表项分别固定为 64 和 16 字节。所有保留字段必须为 0；BSS 不占文件
数据。除 BSS 和空 section 外，每个 section 的文件偏移必须满足其对齐要求且不得
与头部、节表、其他 section 或签名块重叠。
### 5.4 重定位
基础数据重定位与经工具链验证所需的架构指令重定位：
```c
// .reloc：每条 8B
typedef struct {
    uint32_t offset;      // 被修补位置在目标 section 内偏移
    uint8_t  section;     // 目标 section 编号
    uint8_t  type;
    uint8_t  sym_index;   // imports 或内部符号索引
    uint8_t  reserved;
} onenb_reloc_t;
enum {
    ONENB_R_ABS32   = 1,  // 修补为符号绝对地址
    ONENB_R_REL32   = 2,  // 修补为 PC 相对偏移
    ONENB_R_REL16_B = 3,  // Thumb-2 短跳转（预留）
    ONENB_R_XTENSA_L32R = 4,
    ONENB_R_RISCV_PCREL_HI20 = 5,
    ONENB_R_RISCV_PCREL_LO12_I = 6,
    ONENB_R_RISCV_PCREL_LO12_S = 7,
    ONENB_R_RISCV_BRANCH = 8,
    ONENB_R_RISCV_JAL = 9,
    ONENB_R_RISCV_CALL = 10,
    ONENB_R_ABS64 = 11,  // 仅 x86-64：64 位绝对地址
    ONENB_R_ADDEND = 255,
};
```
**修补公式**：
- `ABS32: *addr = sym_value`
- `ABS64: *addr = sym_value`（仅 x86-64，8 字节）
- `REL32: *addr = sym_value - (patch_addr + 4)`
`section` 使用 section type 编号。`sym_index` 为 0–127 时索引 imports；高位为 1
时低 7 位为内部目标 section type（text/rodata/data/bss）。待修补的 32 位字中
保存有符号小端 addend（`ABS64` 使用 64 位），`sym_value` 为导入地址或内部 section 基址加 addend。
打包器必须将 ELF 重定位的 addend 转换为本格式的公式；不能表示的重定位必须拒绝。
指令重定位前必须紧跟一条 `ONENB_R_ADDEND` 记录：其 offset 保存有符号 32 位
addend 的补码，section/sym_index/reserved 为 0；下一条记录描述实际指令并保留
原始操作码。Xtensa L32R 修补向前、按 4 字节对齐的 16 位文字池偏移。RISC-V
PCREL_HI20/LO12 按 RISC-V ELF ABI 的成对 AUIPC 偏移修补；LO12 的 addend 已由
打包器调整为相对于配对 HI20 指令。BRANCH/JAL/CALL 必须验证目标对齐及可表示
范围。无对应指令编码规则的 ELF 重定位必须明确拒绝；R_RISCV_RELAX 是已知
链接器优化提示，不生成运行时记录。
ELF 打包时，Xtensa `R_XTENSA_32` 的原位值和显式 addend 均参与计算，
`R_XTENSA_PLT` 使用显式 addend 并转换为绝对地址。已验证的 Xtensa 本地条件分支、
跳转、直接调用和硬件循环及 RISC-V 本地压缩分支/跳转在合并 text 内静态修补并检查范围；
其他 `SLOT0_OP` 指令及无法表示的目标仍拒绝。`build` 使用 `-O2 -ffreestanding`，
但不能保证任意源码不会生成未列入白名单的编译器或 libc 辅助调用。
**加载三步法**：① 读头校验 → ② 分配（text 用 exec 内存，data 普通堆，bss 清零）→ ③ 遍历 reloc 修补。任一步失败整体回滚，已分配内存全部释放。
### 5.5 符号系统
```c
typedef struct {
    uint32_t name_offset;   // 本 section 内字符串池偏移（无独立 strtab）
    uint32_t value;         // exports: text 内偏移；imports: 0
    uint16_t name_len;
    uint16_t kind;          // 0=函数 1=数据 2=Lua注册表
} onenb_sym_t;
```
exports/imports section 均以 4 字节符号数量开头，随后是该数量的 `onenb_sym_t`
条目和本 section 内的 UTF-8 字符串池；`name_offset` 相对于 section 起始，
`name_len` 为字节数，字符串无需 NUL 结尾。imports 最多 128 项，value 必须为 0；
exports 的 value 为 text 内偏移。
**安全边界原则**：原生库**只能**调用 imports 中声明、且存在于 OneAPI 白名单（第 6 章）的符号，由宿主加载时逐一解析。好处：① 白名单裁剪攻击面 ② ABI 稳定（ESP-IDF 升级不影响老库）③ 权限可审计。
### 5.6 元数据（.meta）
```json
{
  "name": "bme280_native",
  "version": "1.0.0",
  "uuid": "f24beac4-7f6b-4b13-8799-6ec222550f75",
  "abi": 2,
  "permissions": ["gpio", "i2c", "task", "mem_8k"],
  "ram_required": 6144,
  "provides_lua": ["bme280.read", "bme280.init"]
}
```
加载前逐项强制检查：`ram_required` ≤ 库内存池剩余；`permissions` 全部在授权列表内；`arch` 与本机匹配——**所有失败都发生在执行第一条指令之前**。

当前 OneAPI ABI 为 2，OneNB 文件布局版本仍为 1；ABI 不匹配的库必须拒绝，
ABI 1 库须重新编译、打包。x86-64 OneNB 使用 ELF System V 调用约定，导出函数、
OneAPI 函数指针及库回调均使用 `ONENB_CALL`；Windows x64 宿主需要支持该调用约定
的编译器，否则必须拒绝执行。Xtensa 和 RISC-V 使用各自的原生调用约定。
新增的 x86-64 `ABS64` 类型不改变文件字节布局；较旧的 ABI 2 读取器可能拒绝
包含此类型的库。`R_X86_64_32S` 无法安全映射到 `ABS32`，打包器必须拒绝。

当前实现按加载器实例统计池，默认 64 KiB，可通过 `native_pool_bytes` 覆盖。
每库预留 `ram_required + heap_quota`；`mem_Nk` 为 N KiB，只有 `mem` 时为 8 KiB，
多个 `mem_Nk` 不合法，任务栈总预算为 `ram_required - data - bss`。该预算不包含
代码、只读数据和加载器元数据，也不是跨运行时共享的全局物理池。
### 5.7 库入口与 Lua 桥接
```c
// 库唯一必需导出：入口函数
int ONENB_CALL esnb_main(one_api_t *api, const char *args) {
    api->gpio_config(4, ONE_GPIO_OUTPUT);
    one_lua_module_t mod[] = {
        { "read", l_bme280_read },
        { "init", l_bme280_init },
        { 0, 0 }
    };
    api->lua_register_module("bme280", mod);   // 一行注册
    return OS_OK;
}
// 可选导出：esnb_on_unload —— 自清理（关定时器/释放GPIO）
```
Lua 侧体验与纯 Lua 模块完全一致：
```lua
local bme280 = require("bme280")   -- 加载器检查到该模块由 OneNB 提供
local t, h = bme280.read()         -- 直接调用原生机器码
```
调用链：Lua → C 绑定层（栈转换）→ 导入符号间接跳转 → 库内代码；1~2μs 为目标，
当前实现尚未完成基准验证。`api->lua_*` 只允许在该库受保护的 Lua 回调中访问
回调传入的 Lua 状态；任务、定时器及卸载回调不得使用 Lua 栈。
### 5.8 生命周期
```mermaid
stateDiagram-v2
    [*] --> Verified: 读文件+验签+校验头
    Verified --> Loaded: 权限/内存预检→分配exec内存→重定位
    Loaded --> Linked: 解析导入符号
    Linked --> Running: 调用esnb_main（可后台驻留）
    Running --> Unloading: 末引用者触发
    Unloading --> [*]: esnb_on_unload→杀任务→lua注销→释放内存
```
**编译约束（写入开发者文档）**：`-ffunction-sections -fdata-sections -fPIC`，`-fno-exceptions -fno-rtti`（C++），禁用文件/标准库 IO（一律走 OneAPI），`l32r` 字面量池由重定位表自动处理。
当前实现使用协作式任务停止：任务须检查 `task_stop_requested` 并退出；
超时保留代码与资源，调用方必须重试卸载，不能强行释放仍在运行的任务。
### 5.9 工具链路径
```
xtensa-esp32s3-elf-gcc -fPIC -c sensor.c -o sensor.o
onepkg-cli pack-lib sensor.o --arch xtensa \
    --export esnb_main --export l_bme280_read \
    --import es_gpio_config,... --meta meta.json --out sensor.onenb
```
ELF 作为前端交换格式、OneNB 作为运行时格式，各取所长。
---
