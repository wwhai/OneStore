# 应用包与仓库元数据规范

> 本页收录原始项目设计第 7 章，保留原章节编号和正文。原文中的需求、目录、里程碑和性能数字是设计目标，不代表均已实现或验证；当前状态见 [项目 README](../README.md)。[返回文档目录](README.md)。
>
> 原文 7.2 示例用于展示字段，不是可直接打包的 manifest：`publisher.verified` 仅由仓库写入，示例中的 UUID 是缩略形式。可运行示例见 [demo-hello](../apps/demo-hello/manifest.json)。

## 7. 应用包格式 .onepkg 与元数据体系
### 7.1 容器结构
```
demo-weather.onepkg = TAR-like 容器（无压缩，4字节对齐，Flash 友好）
├── manifest.json        APP 元数据（完整重字段）
├── app.lua              Lua 主程序
├── icon.bin             32x32 RGB565
├── icon_hi.bin          64x64 RGB565（详情页用）
├── screenshots/         320x240 RGB565 .bin，≤5张
└── libs/
    ├── xtensa/bme280.onenb
    ├── riscv32/bme280.onenb
    └── x86_64/bme280.onenb
```
容器线格式：8 字节 magic `ONEPKG1\0`；随后是若干条目。每个条目头为小端
`uint16 path_len, uint16 reserved, uint32 size`，接 UTF-8 相对路径、补零至 4 字节
边界、文件数据、再补零至 4 字节边界。全零的 8 字节条目头表示结束，结束后不得
有多余数据。reserved 必须为 0，路径不得为绝对路径或包含 `.`/`..` 路径分量，
不得重复；`manifest.json` 必须是第一项。普通应用必须包含 `app.lua`。
### 7.2 manifest.json（完整元数据，一次设计到位）
```json
{
  "id": "demo-weather",
  "name": "气象站",
  "version": "1.2.0",
  "build": 42,
  "category": "tools",
  "tags": ["sensor", "dashboard", "i2c"],
  "type": "app",
  "summary": "BME280 温湿度监测仪表盘",
  "description": "完整的多行描述。\n功能列表、使用说明、更新亮点等。\n小屏分页显示，每页限200字。",
  "whats_new": "新增历史曲线图；修复夜间模式刷新问题",
  "publisher": {
    "id": "onestore-official",
    "name": "OneStore 官方",
    "url": "https://onestore.example.com",
    "verified": true,
    "sign_key_id": "key-2024-a1"
  },
  "license": "MIT",
  "homepage": "https://github.com/xxx/demo-weather",
  "assets": {
    "icon": "icon.bin",
    "icon_hi": "icon_hi.bin",
    "screenshots": [
      { "file": "screenshots/shot1.bin", "w": 320, "h": 240 },
      { "file": "screenshots/shot2.bin", "w": 320, "h": 240 }
    ]
  },
  "size": 15360,
  "min_sdk": "1.0.0",
  "arch": ["xtensa", "riscv32", "x86_64"],
  "languages": ["zh", "en"],
  "permissions": ["gpio", "i2c", "net"],
  "deps": [
    { "uuid": "0f2a...c8", "id": "bme280_native", "version": "^1.0.0", "optional": false }
  ],
  "created": 1730000000,
  "updated": 1735689000
}
```
### 7.3 字段规范
| 字段                          | 必填 | 约束                                                                                                                                                                 | 用途         |
| ----------------------------- | ---- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------ |
| `id / name / version / build` | ✅    | `build` 为同版本构建号，支持强制更新                                                                                                                                 | 标识         |
| `category`                    | ✅    | **枚举（冻结，只可追加）**：`tools / game / dashboard / sensor / automation / social / music / education / system / driver / demo`                                   | 分类导航     |
| `tags`                        | ⭕    | 附加标签，多选                                                                                                                                                       | 搜索/过滤    |
| `type`                        | ✅    | **枚举**：`app / widget / driver / game / system`；`driver` 让纯 OneNB 组件作为独立目录项被浏览安装——硬件扩展生态的商店入口；`system` 为商店自带系统 APP（不可卸载） | 类型过滤     |
| `summary`                     | ✅    | ≤30 字，列表页显示                                                                                                                                                   | 列表         |
| `description`                 | ✅    | 多行长描述，详情页分页展示                                                                                                                                           | 详情         |
| `whats_new`                   | ⭕    | 更新日志（最新版本），更新确认对话框显示                                                                                                                             | 更新流程     |
| `publisher.id / verified`     | ✅    | `id` 在应用包和仓库元数据中必填；`verified` 禁止出现在开发者应用包中，由仓库服务端设置并签署，仅仓库元数据必填。设备仅在仓库签名验证通过时显示 V 徽章。 | 信任体系     |
| `publisher.sign_key_id`       | ⭕    | 关联签名密钥，为验签体系预留                                                                                                                                         | 引擎（预留） |
| `license / homepage`          | ⭕    | 合规与溯源                                                                                                                                                           | 详情页       |
| `assets.screenshots`          | ⭕    | 详情页轮播图                                                                                                                                                         | UI 详情      |
| `size / min_sdk / arch`       | ✅    | 安装预检                                                                                                                                                             | 引擎         |
| `languages`                   | ⭕    | 多语言支持声明                                                                                                                                                       | UI           |
| `permissions`                 | ✅    | **APP 级权限汇总 = APP 自身 + 依赖库权限并集**，安装前展示                                                                                                           | 安装确认     |
| `deps.optional`               | ⭕    | 可选依赖：缺失时降级安装而非拒绝                                                                                                                                     | 引擎         |
| `created / updated`           | ✅    | 排序（"最近更新"默认）                                                                                                                                               | UI/服务端    |
### 7.4 index.json（仓库清单，轻/重字段分离）
**设计原则**：列表页渲染只依赖轻量字段，避免小屏与低带宽取全部重数据；detail 按需拉取并缓存。
```json
{
  "generated": 1735689000,
  "categories": ["tools", "game", "driver", "system"],
  "apps": [
    {
      "id": "demo-weather",
      "name": "气象站",
      "version": "1.2.0",
      "build": 42,
      "category": "tools",
      "type": "app",
      "summary": "BME280 温湿度监测仪表盘",
      "size": 15360,
      "icon": "icons/demo-weather.bin",
      "publisher": { "id": "onestore-official", "verified": true },
      "updated": 1735689000,
      "detail": "apps/demo-weather/detail.json"
    }
  ]
}
```
### 7.5 解析规则（唯一，无历史包袱）
1. **未知字段 → 跳过忽略**（JSON 解析器 default 分支，保证未来追加字段无需同步升级所有设备）
2. **必填字段缺失 → 报错拒绝**，禁止填占位值静默容忍损坏数据
3. **枚举字段（category/type）不在合法集内 → 报错拒绝**
4. **禁止任何“旧格式分支”逻辑**——绿地项目只有一个格式
5. 开发者应用包中的 manifest 不得包含 `publisher.verified`；仓库生成的 index 和
   detail 必须包含该字段。这是两个用途明确的现行数据契约，并非旧格式分支。
6. 仓库可在 `index.json.sig`、`detail.json.sig` 中提供对应 JSON 原始字节的 64 字节
   Ed25519 分离签名。设备用宿主配置的仓库公钥验签，只有验签成功的数据可以显示
   `verified`；显式启用的本地免签开发模式中一律不显示 V 徽章。
7. 仓库生成的 detail 附带 `package_sha256`（64 个小写十六进制字符），绑定对应
   `.onepkg` 的完整字节；安装前必须核验。开发者应用包中的 manifest 不设置此字段。
### 7.6 依赖解析规则（扁平依赖，禁止库依赖库）
```mermaid
flowchart TD
    A[安装.onepkg] --> B{解析deps}
    B -->|设备已有匹配库<br>uuid+语义化版本兼容| C[复用，引用计数+1]
    B -->|缺失| D{optional?}
    D -->|false| D2[UI确认<br>需安装组件 xxx KB]
    D -->|true| D3[降级安装，不装该库]
    D2 & D3 --> E[按PAL的arch选择<br>libs/arch/下.onenb安装到/store/libs/]
    C & E --> F[安装app.lua → 更新installed_index]
    G[卸载APP] --> H[依赖引用计数-1]
    H -->|归零| I[提示用户是否移除组件]
```
---
