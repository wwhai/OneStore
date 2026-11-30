# 功能需求

> 本页收录原始项目设计第 4 章，保留原章节编号和正文。原文中的需求、目录、里程碑和性能数字是设计目标，不代表均已实现或验证；当前状态见 [项目 README](../README.md)。[返回文档目录](README.md)。

## 4. 功能需求
### 4.1 FR-1 商店核心引擎（os_core，P0）
| 编号   | 需求                                                                                                                                 |
| ------ | ------------------------------------------------------------------------------------------------------------------------------------ |
| FR-1.1 | 从仓库拉取 `index.json` 清单（轻量字段），内置轻量 JSON 解析器（≤300行，仅支持本格式）解析为应用列表                                 |
| FR-1.2 | 按需拉取 `detail.json`（重字段），缓存至 `/store/cache/detail/<id>.json`，已缓存则离线可用；API `os_get_app_detail(id, cb)` 异步返回 |
| FR-1.3 | 下载指定 APP（流式接收 + 进度回调），写入 `/store/apps/`                                                                             |
| FR-1.4 | 下载状态机：`IDLE→DOWNLOADING→DONE/ERROR`，禁止 goto，全错误分支处理                                                                 |
| FR-1.5 | 已装应用管理：扫描安装目录、查询、卸载、语义化版本更新检测（`major.minor.patch`，支持 `^` 兼容匹配）                                 |
| FR-1.6 | 依赖解析（见第 7 章）与组件级安装；安装预检（arch/min_sdk/内存/权限），权限汇总通过回调交 UI 确认                                    |
| FR-1.7 | 所有内存操作走 PAL 的 `mem_alloc/mem_free`，不直接调用 malloc                                                                        |
### 4.2 FR-2 OneRT 应用运行时（Lua 5.3，P0）
| 编号   | 需求                                                                                       |
| ------ | ------------------------------------------------------------------------------------------ |
| FR-2.1 | APP 为 `.lua` 文件，返回标准生命周期接口表（见 4.2.1）                                     |
| FR-2.2 | 生命周期调度：`onStart(ctx)→onLoop(dt)→onStop`，事件 `onTouch/onKey`，未实现的回调安全跳过 |
| FR-2.3 | 单 APP 运行模型；启动新 APP 前强制调用前一 APP 的 `onStop`                                 |
| FR-2.4 | 崩溃捕获：Lua error 返回错误串+行号，商店恢复，宿主不受影响                                |
| FR-2.5 | APP 完全隔离：`onStop` 时关闭定时器 → `lua_close` → 重建 VM                                |
| FR-2.6 | 标准 API 命名空间：`os.ui`（LVGL封装）/ `os.timer` / `os.net` / `os.fs` / `os.log`         |
| FR-2.7 | APP 数据沙盒：`/store/apps/<id>/data/`，`os.fs` 限定其中读写                               |
| FR-2.8 | `require` 扩展加载顺序：APP 沙盒 → OneNB 注册模块 → 内置模块                               |
| FR-2.9 | 裁剪配置：`-DLUA_32BITS`，仅保留 base/math/string/table                                    |
**4.2.1 APP 开发模板（对外契约）**
```lua
-- app.lua 必须返回一个表
local app = {}
function app:onStart(ctx)
    self.label = os.ui.label({ text = "Hello!", x = 100, y = 100 })
end
function app:onLoop(dt) end            -- dt: 毫秒
function app:onTouch(x, y, evt) end    -- evt: down/move/up
function app:onKey(key) end            -- up/down/left/right/back/ok
function app:onStop()
    os.ui.destroy(self.label)
end
return app
```
### 4.3 FR-3 商店 UI（P0/P1）
| 编号    | 需求                                                                                                             | 优先级 |
| ------- | ---------------------------------------------------------------------------------------------------------------- | ------ |
| FR-3.1  | LVGL v8，320x240：列表页（图标+名称+summary，每页7行滚动）→ 详情页 → 已装页                                      | P0     |
| FR-3.2  | 列表页顶栏**分类 Tab** 横向滚动（全部/工具/游戏/驱动…），纯本地过滤，不触发网络                                  | P1     |
| FR-3.3  | 详情页 3 页布局：① 概要（图标+summary+大小+发布者 V 徽章+下载按钮）② 长描述分页滚动 ③ 截图轮播+权限列表+更新日志 | P1     |
| FR-3.4  | 依赖确认对话框：安装含 OneNB 依赖的 APP 时提示“需安装组件 xxx (KB)”                                              | P1     |
| FR-3.5  | 安装确认对话框：显示权限摘要（“需要 GPIO、I2C、网络权限”）+ whats_new，确认后开始下载                            | P1     |
| FR-3.6  | 卸载引用计数归零提示：“组件 xxx 已无使用者，是否移除”                                                            | P1     |
| FR-3.7  | detail.json 加载中显示 LVGL 骨架占位；列表/滚动操作只用已缓存数据，不得触发网络                                  | P1     |
| FR-3.8  | 错误提示 lv_msgbox，3 秒自动消失；下载进度经 `lv_async_call` 转发避免跨线程 UI 操作                              | P0     |
| FR-3.9  | UI 与引擎解耦：UI 仅查询 `os_get_state`，不假设时序                                                              | P0     |
| FR-3.10 | 可用性约束：字号 ≥14，按钮 ≥40px 高                                                                              | P0     |
| FR-3.11 | 无屏 CLI 模式：串口命令 `store list / detail / download / run / uninstall`                                       | P1     |
| FR-3.12 | 返回商店手势/按键约定（宿主可注册物理键）；默认排序 `updated` 倒序                                               | P1     |
### 4.4 FR-4 PAL 平台适配层契约（P0）
```c
// os_pal.h —— 全部为函数指针，宿主可覆盖 SDK 默认实现
typedef struct {
    /* 网络 */
    int  (*http_get)(const char *url, http_resp_cb cb, void *user);
    /* 文件系统 */
    int  (*fs_write)(const char *path, const uint8_t *data, size_t len);
    int  (*fs_read)(const char *path, uint8_t **buf, size_t *len);
    bool (*fs_exists)(const char *path);
    int  (*fs_delete)(const char *path);
    /* 内存 */
    void* (*mem_alloc)(size_t size);
    void  (*mem_free)(void *ptr);
    /* 任务 */
    int  (*task_create)(void (*fn)(void*), const char *name,
                        uint32_t stack, int prio, void *arg);
    /* 架构标识（OneNB 选择用） */
    const char *arch;    // "xtensa" / "riscv32" / "x86_64"
    /* 日志 */
    void (*log)(int level, const char *tag, const char *fmt, ...);
} os_pal_t;
```
SDK 提供 `pal_esp32`（esp_http_client / FATFS + wear levelling / heap_caps / xTaskCreate）与 `pal_sdl`（libcurl / stdio / malloc）两套默认实现。设备端采用经确认的 FATFS 方案，以支持真实目录及目录重命名；断电恢复仍需单独的事务日志，不能仅依赖 FATFS。
### 4.5 FR-5 宿主集成 API（P0）
**验收标准：宿主项目新增 ≤30 行代码获得完整商店。**
```c
os_config_t cfg = {
    .repo_url = "https://myserver.com/store",
    .use_gui  = true,        // false → CLI 模式
    .pal      = NULL,        // NULL → 使用默认实现
};
os_init(&cfg);               // 启动商店任务（优先级 IDLE+2，栈 8KB）
os_open();                   // 显示商店（宿主控制时机）
os_set_home_button(GPIO_NUM_0);  // 可选：注册返回商店按键
```
### 4.6 FR-6 仓库服务端（P0）
| 编号   | 需求                                                                                                     |
| ------ | -------------------------------------------------------------------------------------------------------- |
| FR-6.1 | `index.json`（轻量字段）+ `detail.json`（重字段）双文件规范（见第 7 章）                                 |
| FR-6.2 | `tools/repo_server.py`：扫描 APP 目录自动生成双清单 + 本地 HTTP 托管（CORS 开放），子命令 `serve / pack` |
| FR-6.3 | 图标：32x32 RGB565 原始 .bin（免 PNG 解码）；截图：320x240 RGB565 .bin，单张 ≤150KB，最多 5 张           |
### 4.7 FR-7 OneSim 模拟器（P0，规格见第 8 章）
### 4.8 FR-8 OneNB 加载器（P0，规格见第 5、6 章）
| 编号   | 需求                                                                                                                                                                     |
| ------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| FR-8.1 | 格式解析器 ≤2KB C 代码；验头（magic/version/arch/abi/CRC32/总长）→ 失败安全返回错误码                                                                                    |
| FR-8.2 | 加载：权限与内存预检 → `MALLOC_CAP_EXEC` 分配 text → 普通堆分配 data/bss → 逐条重定位（ABS32 / REL32）→ 导入符号查 `one_api_t`（未解析则整体回滚释放）→ 调用 `esnb_main` |
| FR-8.3 | 卸载（强制顺序）：调 `esnb_on_unload`（若导出）→ 杀库创建任务（加载器登记）→ `lua_unregister` 注册模块 → 释放内存池                                                      |
| FR-8.4 | 引用计数：按 uuid+version 匹配已加载库，`os_nb_retain/release`，末引用者触发卸载                                                                                         |
| FR-8.5 | Lua 桥接：`api->lua_register_module(name, mod)` 一行注册，APP `require` 无缝接入，单次调用开销 ≤2μs                                                                      |
### 4.9 FR-9 onepkg-cli 工具链（P0）
| 编号   | 需求                                                                                                                                          |
| ------ | --------------------------------------------------------------------------------------------------------------------------------------------- |
| FR-9.1 | `pack-lib`：GCC ELF relocatable object → .onenb（pyelftools），`--export/--import/--meta/--arch`                                              |
| FR-9.2 | import 符号不在白名单 JSON → 报错退出；未知 ELF 重定位类型 → 报错并列出，禁止静默跳过                                                         |
| FR-9.3 | `build`：源码 → 交叉编译（`--cc` 可覆盖）→ 打包 → 多架构 .onenb                                                                               |
| FR-9.4 | `pack-app`：目录 → .onepkg 容器（TAR-like，4 字节对齐）；**manifest 校验：必填字段缺失/summary 超长/category/type 不在枚举内 → 报错拒绝打包** |
| FR-9.5 | `validate`：独立 manifest 校验子命令，供 CI 使用                                                                                              |
| FR-9.6 | `img2bin`：PNG → 320x240（或 32x32）RGB565 .bin（Pillow）                                                                                     |
| FR-9.7 | 签名占位：写入 SHA-256 块，开发期本地免签模式；**`verified` 字段仅服务端可设置，打包工具无权写入**                                            |
### 4.10 FR-10 跨平台（P2，见第 13 章）
---
