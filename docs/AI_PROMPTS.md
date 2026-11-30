# 原始 LLM 辅助开发提示词

> 本页收录原始项目设计第 14 章，保留原章节编号和正文。原文中的需求、目录、里程碑和性能数字是设计目标，不代表均已实现或验证；当前状态见 [项目 README](../README.md)。[返回文档目录](README.md)。
>
> 这些提示词是原始设计资料，包含阶段性假设，不应代替当前契约、实现和仓库规则。

## 14. LLM 辅助开发提示词包
> **使用纪律**：按提示词 0→8 顺序，**同一对话**逐个投喂，每步验证编译通过再进下一步；新开会话时先贴入提示词 0 的产出（三个头文件）。提示词 0 的产出是后续一切的宪法。
### 提示词 0：架构契约（最先执行，最重要）
```
你是资深嵌入式架构师。我们要构建 OneStore：ESP32应用商店中间件，含PC端
OneSim模拟器和OneNB原生扩展库系统。命名规范：标识符统一os_前缀，原生库
格式OneNB(.onenb)，应用包.onepkg。
【架构铁律】
1. 三层分离：core/（纯C99，零平台依赖，内存只用os_pal_t的mem_alloc/
   mem_free，绝不直接调用malloc/ESP-IDF API）；pal/（函数指针结构体）；
   runtime/ui/sim构建其上。
2. core/ + ui/ + APP代码在PC与ESP32上逐字节相同，仅pal不同。
3. CMake双target：sim（SDL2+libcurl）与esp32（ESP-IDF组件）。
4. 元数据/格式解析规则唯一：未知字段跳过忽略（唯一向前兼容规则），
   必填字段缺失/枚举非法/版本不匹配→报错拒绝。禁止为任何"旧格式"
   写分支逻辑。
5. OneNB格式为最终设计，禁止更改布局：
[paste: 本文档第5.2~5.6节全部C结构体与枚举定义、
        第5.4节重定位类型与修补公式、
        第6章 one_api_t 完整定义]
请输出：
a) 完整目录树（每个文件一句话说明）
b) include/os_pal.h 完整代码
c) include/os_store.h 完整代码（os_init/os_open/os_close/os_refresh/
   os_download/os_install/os_uninstall/os_launch/os_get_state/
   os_get_app_detail，os_config_t、os_app_info_t、完整错误码枚举
   含OS_ERR_MANIFEST_INVALID/OS_ERR_MANIFEST_VERSION）
d) include/onenb.h 完整代码
e) CMakeLists.txt 双target骨架
只定契约和骨架，不实现逻辑，要求可直接编译。
```
### 提示词 1：核心引擎
```
基于上轮的 os_pal.h / os_store.h，实现 core/os_core.c 和 core/os_manifest.c：
1. os_manifest.c：内置轻量JSON解析器（≤300行，无外部库，仅解析本文档
   7.2/7.4节格式）。解析规则严格按7.5节：未知字段跳过、必填缺失报错、
   枚举非法报错、无任何旧格式分支。
2. os_core.c：
   - os_refresh：HTTP拉取index.json→解析→存入context
   - os_get_app_detail(id, cb)：异步拉取detail.json，缓存到
     /store/cache/detail/<id>.json，命中缓存立即回调
   - os_download：状态机 IDLE→DOWNLOADING→DONE/ERROR，流式接收+
     进度回调，写入 /store/apps/
   - os_uninstall / os_get_installed_list（扫描目录）
   - os_version_cmp 语义化版本比较（支持 ^ 兼容匹配）
   - 安装预检：arch/min_sdk/内存/权限汇总（APP自身+依赖库权限并集），
     通过回调交UI确认后才发起下载
3. 所有错误路径处理（下载失败/JSON损坏/存储满），返回明确错误码，
   绝不crash，禁止goto。
4. 附每个公开函数的单元测试用例清单（描述即可）。
```
### 提示词 2：OneRT（Lua 运行时）
```
实现 runtime/os_lua_rt.c 和 runtime/os_api_lua.c。使用Lua 5.3源码
（裁剪：-DLUA_32BITS，仅保留base/math/string/table）。
os_lua_rt.c：
1. os_app_load(id)：从/store/apps/读.lua，luaL_loadbuffer，错误捕获
   返回行号+消息，绝不crash宿主。
2. 生命周期：os_app_start（调onStart）/os_app_loop(dt)/os_app_stop/
   os_app_touch/os_app_key，未实现的回调安全跳过。
3. os_app_stop完全清理：关Lua定时器→lua_close→重建VM，APP间完全隔离。
4. require扩展加载顺序：APP沙盒data/ → OneNB注册模块 → 内置模块。
os_api_lua.c：绑定os命名空间：
- os.ui：封装LVGL label/btn/image/container，对象table+__gc管理，
  提供 os.ui.destroy；接口极简（参数用table）
- os.timer.every(ms,fn) / os.timer.after(ms,fn)
- os.net.http_get(url,cb)
- os.fs：限定APP沙盒目录读写
- os.log.print
LVGL操作必须在LVGL任务上下文执行，用队列转发避免竞态。
APP接口契约严格按本文档4.2.1模板。
```
### 提示词 3：OneSim 模拟器（核心亮点）
```
实现 sim/ 目录。验收标准：./build/onesim 启动→商店→分类浏览→
下载demo-hello→运行→修改app.lua保存→按R热重载立即生效→全程不重启。
sim/main.c：
1. SDL2窗口960x720，LVGL渲染320x240×3缩放，30fps节流（SDL_GetTicks）。
2. 输入映射：鼠标=触摸（坐标÷3）；方向键/WASD=os_app_key；ESC=back；
   空格=ok。
3. 事件循环：SDL泵事件→lv_timer_handler()→os_app_loop(dt)。
sim/hot_reload.c：
1. 终端按R 或 APP文件mtime变化触发：os_app_stop→重读.lua→os_app_start。
2. 语法错误：打印完整Lua堆栈+行号到终端，不退出模拟器。
3. 打印reload耗时。
（OneNB热重载：按R时对已加载库执行os_nb_unload+reload，依赖提示词5）
pal/pal_sdl/：libcurl实现http_get（进度回调），stdio实现fs（根目录
./simroot/），malloc包装mem，printf彩色日志，离线模式开关。
```
### 提示词 4：商店 UI
```
实现 ui/store_ui.c（LVGL v8，320x240），严格按本文档4.3节：
1. 列表页：图标+名称+summary每页7行滚动；顶栏分类Tab横向滚动
   （全部/工具/游戏/驱动...），纯本地过滤不触发网络。
2. 详情页3页布局：①概要（图标_hi+summary+大小+发布者V徽章+下载按钮）
   ②长描述分页滚动 ③截图轮播+权限列表+whats_new。
   detail.json加载中显示LVGL骨架占位。
3. 依赖确认对话框 + 安装权限确认对话框（"需要GPIO、I2C、网络权限"）
   + 卸载引用计数归零提示。
4. lv_msgbox错误提示3秒自动消失；进度经lv_async_call转发。
5. UI只通过os_get_state/os_get_app_detail查询，不假设时序；
   字号≥14，按钮≥40px。
同时实现 ui/store_cli.c（无屏模式：store list/detail/download/run/
uninstall）。
```
### 提示词 5：OneNB 加载器
```
实现 core/native/。格式严格按提示词0冻结的 onenb.h，禁止更改布局：
core/native/onenb_loader.c：
1. os_nb_verify(buf,len)：校验magic/version/arch(与本机PAL的arch字段
   匹配)/abi/header_crc32/total_size，全部失败返回具体错误码。
2. os_nb_load(path, api, out_handle)：
   a. 读文件→verify→校验meta的permissions均在授权列表内
   b. ram_required ≤ 库内存池剩余才允许加载
   c. heap_caps_malloc(MALLOC_CAP_EXEC)分配text，普通heap分配data，
      bss清零
   d. 逐条重定位：ABS32写绝对地址；REL32写(符号值-地址-4)；
      导入符号通过one_api_t查表，未解析→释放全部已分配内存并返回
      OS_ERR_UNRESOLVED_SYM
   e. 解析exports→调用entry esnb_main(one_api_t*, NULL)
3. os_nb_unload(handle)：强制顺序按本文档5.8节：引用计数>1则减一；
   否则调esnb_on_unload(若导出)→杀该库spawn的任务（加载器登记）→
   lua_unregister所有注册模块→释放内存。
4. os_nb_retain/release按uuid+version匹配做引用计数。
5. core/native/one_api.c：实现one_api_t全部白名单函数，ESP32侧用
   ESP-IDF驱动，PC侧Mock（gpio写文件模拟等）。
输出 onenb_loader.c、one_api.c、单元测试计划（重点：arch不符/符号
未解析/ram超限/双APP共享库/加载失败整体回滚）。
```
### 提示词 6：onepkg-cli 工具链
```
实现 tools/onepkg_cli.py（Python，依赖pyelftools、Pillow）：
1. pack-lib：GCC ELF relocatable object → .onenb
   - 解析.text/.rodata/.data/.bss/.rel.*、符号表
   - --export写exports；被引用且在--import内的未定义符号写imports，
     import不在one_api_whitelist.json→报错退出
   - ELF R_XTENSA_32→ONENB_R_ABS32；pc相对→ONENB_R_REL32；
     未知重定位类型报错并列出，禁止静默跳过
   - --arch xtensa/riscv32/x86_64；--meta生成meta section；
     写header_crc32，签名块留SHA-256占位
2. build：源码→调用交叉编译器（--cc可覆盖）→pack-lib→多arch输出
3. pack-app：目录→.onepkg容器（TAR-like，4字节对齐，结构按7.1节）；
   manifest校验严格按7.3节：必填字段缺失/summary超长/category/type
   不在枚举内→报错拒绝打包；verified字段从CLI移除（仅服务端可设置）
4. validate：独立manifest校验子命令，供CI使用
5. img2bin：PNG→320x240或32x32 RGB565 .bin（Pillow），支持缩放
6. serve：开发仓库（index.json+detail.json双清单生成+CORS，
   --port --root）
7. 附示例库 demo_bme280.c（one_api的i2c读传感器 + lua_register_module
   注册bme280模块）和 C源码→打包→APP require 全流程命令文档。
```
### 提示词 7：ESP32 PAL + 集成示例
```
实现 pal/pal_esp32/ 与 examples/host_demo/（ESP-IDF v5.x组件）：
pal_esp32：
1. http_get：esp_http_client流式+进度回调，4KB缓冲。
2. fs：FATFS + wear levelling 挂载"store"分区（1.5MB），write/read/exists/delete。
3. mem：heap_caps_malloc(8BIT)包装；库内存池独立创建（配额统计）。
4. task：xTaskCreate，商店任务IDLE+2，栈8KB。
5. arch探测：读取芯片型号填入PAL的arch字段（esp32→xtensa，
   esp32c3→riscv32）。
6. 附partitions_store.csv与sdkconfig.defaults。
examples/host_demo/main.c：≤30行完整集成（按本文档4.5节代码）：
WiFi连接（引用官方示例）+ os_init + os_open + BOOT键注册。
演示宿主原有任务（LED闪烁）与商店共存。输出全部文件+集成README。
```
### 提示词 8：示例 APP + 文档收尾
```
1. 示例APP（严格按4.2.1接口模板，manifest严格按7.2/7.3节完整字段）：
   - demo-hello：文字+点击计数按钮（最小范本）
   - demo-clock：时间显示+os.timer用法
   - demo-2048：完整可玩，触摸滑动+方向键，os.fs存最高分
   - demo-weather：⭐完整分层示范——app.lua做UI，libs/<arch>/
     bme280.onenb做硬件驱动，require("bme280")调用，
     展示"Lua逻辑+C驱动"模式。manifest含publisher/category/
     permissions/whats_new/screenshots全部字段，附2张截图bin
     （用img2bin从占位PNG生成）。
2. 文档（内容基于本文档对应章节展开为独立指南）：
   - docs/ONENB_SPEC.md：OneNB格式完整规范（字节布局/重定位公式/
     权限模型/签名流程），措辞正式——ABI宪法
   - docs/ONEAPI_SPEC.md：白名单函数契约（签名/语义/错误码/权限组）
   - README.md：架构图、双端构建命令、3分钟快速开始
   - docs/INTEGRATION.md：宿主集成指南（≤30行，含分区表修改）
   - docs/APP_DEV.md：APP开发指南（含OneSim工作流：改码→按R→看效果
     →上板；manifest字段填写说明）
   - docs/TROUBLESHOOTING.md（模拟器黑屏/下载失败/Lua错误定位/
     Flash不足/OneNB重定位排查——建议输出重定位前后hex dump方法）
3. 对照M1-M6里程碑输出完成度自查表与已知限制。
```
---
