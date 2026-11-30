# 项目结构、里程碑与路线图

> 本页收录原始项目设计第 11、12、13 章，保留原章节编号和正文。原文中的需求、目录、里程碑和性能数字是设计目标，不代表均已实现或验证；当前状态见 [项目 README](../README.md)。[返回文档目录](README.md)。
>
> 原文的目录树、里程碑和跨平台内容是设计规划，不等同于当前仓库结构或完成状态。

## 11. 目录结构与命名规范
```
onestore/
├── core/                          # 纯C99核心引擎（双端共用）
│   ├── include/
│   │   ├── os_store.h             # 对外API（os_init/open/close/refresh/
│   │   │                          #   download/install/uninstall/launch/
│   │   │                          #   get_state/get_app_detail
│   │   │                          #   + os_config_t + 错误码枚举）
│   │   ├── os_pal.h               # PAL契约
│   │   └── onenb.h                # OneNB格式定义 ⭐ABI宪法
│   ├── os_core.c                  # 清单/下载状态机/应用管理/依赖解析
│   ├── os_manifest.c              # manifest/index/detail JSON解析
│   │                              #   （内置轻量JSON解析器）
│   └── native/
│       ├── onenb_loader.c         # OneNB加载器
│       └── one_api.c              # OneAPI白名单实现
├── runtime/                       # OneRT
│   ├── os_lua_rt.c                # VM创建/生命周期/错误捕获/require扩展
│   └── os_api_lua.c               # os.ui/timer/net/fs/log 绑定
├── ui/
│   ├── store_ui.c                 # LVGL商店界面（双端共用）
│   └── store_cli.c                # 串口CLI商店
├── pal/
│   ├── pal_esp32/                 # ESP-IDF实现 + partitions_store.csv
│   ├── pal_sdl/                   # PC实现
│   └── (pal_linux/ 后续规划)
├── sim/                           # OneSim
│   ├── main.c
│   └── hot_reload.c
├── tools/
│   ├── repo_server.py             # 开发仓库托管+双清单生成
│   ├── onepkg_cli.py              # pack-lib / build / pack-app /
│   │                              #   validate / img2bin / serve
│   ├── onepkg_sign.py             # 签名工具（占位）
│   └── one_api_whitelist.json     # 白名单机读版
├── apps/
│   ├── demo-hello/                # 最小范本
│   ├── demo-clock/
│   ├── demo-2048/                 # os.fs 存最高分
│   └── demo-weather/              # ⭐ Lua UI + OneNB C驱动 完整分层示范
│       ├── manifest.json / app.lua / icon.bin
│       ├── screenshots/
│       └── libs/{xtensa,riscv32,x86_64}/bme280.onenb
├── examples/host_demo/            # ≤30行ESP-IDF最小集成示例
├── CMakeLists.txt                 # 双target: sim / esp32
└── docs/
    ├── ONENB_SPEC.md              # ⭐ABI宪法（第5章展开）
    ├── ONEAPI_SPEC.md             # ⭐白名单契约（第6章展开）
    ├── INTEGRATION.md / APP_DEV.md / TROUBLESHOOTING.md
```
---

## 12. 里程碑与验收标准
| 里程碑 | 内容                         | 验收标准                                                             | 预估  |
| ------ | ---------------------------- | -------------------------------------------------------------------- | ----- |
| M1     | core + PAL契约 + OneSim骨架  | 模拟器拉取清单、分类浏览列表                                         | 1周   |
| M2     | OneRT + 热重载               | 改 Lua 按 R 立即生效，错误不退出                                     | 1周   |
| M3     | 商店UI + 下载安装闭环        | 分类Tab→详情页→权限确认→下载→运行→卸载全通                           | 1周   |
| M4     | **OneNB加载器 + onepkg-cli** | C库打包→Lua require→模拟器跑通；arch不符/符号缺失/内存超限均优雅报错 | 2-3周 |
| M5     | ESP32移植 + .onepkg依赖      | 同一 APP 上板行为一致；依赖组件自动安装；双APP共享库引用计数正确     | 1周   |
| M6     | 示例生态 + 文档              | 外部固件 30 行集成；demo-weather 双端跑通；四份文档齐备              | 1周   |
**终验清单**：
- [ ] 模拟器：商店全流程（分类/详情/权限确认/热重载）+ x86_64 OneNB
- [ ] ESP32：同一 .onepkg 零修改运行，真实 GPIO/I2C 生效
- [ ] 负例：arch 不符 / 白名单外 import / ram 超限 / Flash 写满 / APP 崩溃 / manifest 必填缺失 / 枚举非法 —— 宿主全不重启，错误信息明确
- [ ] 宿主原有任务与商店任务共存无相互干扰
---

## 13. 跨平台路线图
架构铁律（PAL 隔离 + 共享 core + OneNB 多架构）使跨平台成为“写一个新 PAL”的工作量，**格式、工具链、APP 生态零改动**。
| 编号  | 需求                | 说明                                                                                                                                                         |
| ----- | ------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| FR-11 | pal_linux           | 树莓派/工控网关；net/fs/mem 提为公共 `pal/posix/`；渲染后端可选 `--headless`（CLI）/ framebuffer+tslib / SDL2；systemd service 示例 + aarch64 交叉 toolchain |
| FR-12 | OneAPI 平台能力矩阵 | `os.platform()` API；各平台函数可用性标注（Windows gpio → Mock）                                                                                             |
| FR-13 | OneNB 新增 aarch64  | onepkg-cli `--arch aarch64`                                                                                                                                  |
| FR-14 | Windows 工控机支持  | 复用 pal_sdl 变体（可选）                                                                                                                                    |
验收：同一份 demo-weather.onepkg 不做修改，在树莓派上安装运行，OneNB 加载 `libs/aarch64/` 版本。
---
