# OneStore 文档目录

本目录按主题整理了项目定义文档的全部 15 章，保留原章节编号和正文；各专题是设计文档的维护位置。

原设计中的需求、性能指标、目录树、里程碑和开发提示词是目标或规划，不代表已经实现或通过验收。实际功能与已知限制见 [项目 README](../README.md)；可编译的 API 和格式声明以相应头文件为准。

## 原始文档声明

原始标题为“OneStore —— 嵌入式应用商店中间件”，文档类型为“项目定义文档”。

> **文档状态**：初始设计，绿地项目，无历史包袱
> **文档用途**：项目唯一权威参考，供开发、LLM 辅助编码、架构评审使用
> **冻结声明**：第 5 章 OneNB 格式规范与第 6 章 OneAPI 白名单为 ABI 宪法，一经第三方发布库即进入变更控制流程

## 设计与契约

| 文档 | 原设计章节 | 内容 |
| --- | --- | --- |
| [项目定位与系统架构](ARCHITECTURE.md) | [1. 项目概述](ARCHITECTURE.md#1-项目概述)、[2. 用户角色与核心场景](ARCHITECTURE.md#2-用户角色与核心场景)、[3. 系统架构](ARCHITECTURE.md#3-系统架构) | 产品范围、角色、场景、分层和架构铁律 |
| [功能需求](FUNCTIONAL_REQUIREMENTS.md) | [4. 功能需求](FUNCTIONAL_REQUIREMENTS.md#4-功能需求) | 核心、运行时、UI、PAL、宿主、仓库、模拟器与工具链需求 |
| [OneNB 格式规范](ONENB_SPEC.md) | [5. OneNB 原生库格式规范（ABI 宪法）](ONENB_SPEC.md#5-onenb-原生库格式规范) | 文件布局、重定位、元数据、加载和生命周期 |
| [OneAPI 白名单契约](ONEAPI_SPEC.md) | [6. OneAPI 白名单契约](ONEAPI_SPEC.md#6-oneapi-白名单契约) | 原生库 API、权限组和 ABI 约定 |
| [应用包与仓库元数据](PACKAGE_SPEC.md) | [7. 应用包格式 .onepkg 与元数据体系](PACKAGE_SPEC.md#7-应用包格式-onepkg-与元数据体系) | `.onepkg`、manifest、仓库清单及依赖设计 |
| [OneSim 设计](ONESIM_DESIGN.md) | [8. OneSim 模拟器（即时调试框架）](ONESIM_DESIGN.md#8-onesim-模拟器) | 模拟器、输入、热重载与验收目标 |
| [非功能需求、安全与风险](QUALITY_SECURITY.md) | [9. 非功能需求](QUALITY_SECURITY.md#9-非功能需求)、[10. 安全模型](QUALITY_SECURITY.md#10-安全模型)、[15. 风险与已知限制](QUALITY_SECURITY.md#15-风险与已知限制) | 资源与性能目标、安全边界、风险和限制 |
| [项目结构、里程碑与路线图](PROJECT_PLAN.md) | [11. 目录结构与命名规范](PROJECT_PLAN.md#11-目录结构与命名规范)、[12. 里程碑与验收标准](PROJECT_PLAN.md#12-里程碑与验收标准)、[13. 跨平台路线图](PROJECT_PLAN.md#13-跨平台路线图) | 规划目录、验收标准和跨平台路线 |
| [原始 LLM 辅助开发提示词](AI_PROMPTS.md) | [14. LLM 辅助开发提示词包](AI_PROMPTS.md#14-llm-辅助开发提示词包) | 初始阶段的开发提示词，供追溯设计时参考 |

原设计第 5、6 章对 OneNB 和 OneAPI 的冻结声明仍适用。当前声明见 [onenb.h](../core/include/onenb.h)，符号与权限见 [one_api_whitelist.json](../tools/one_api_whitelist.json)；ABI 和兼容影响见 [README 的 Contract Impact](../README.md#contract-impact)。

## 实用指南

| 文档 | 适用读者 |
| --- | --- |
| [宿主集成指南](INTEGRATION.md) | 将 OneStore 接入 ESP-IDF 固件的开发者 |
| [应用与原生库开发指南](APP_DEV.md) | 编写 Lua 应用、使用 OneSim、打包 OneNB 的开发者 |
| [故障排查](TROUBLESHOOTING.md) | 排查构建、仓库、Lua、OneNB 和存储问题 |

## 建议阅读顺序

1. 了解项目：[架构](ARCHITECTURE.md) → [功能需求](FUNCTIONAL_REQUIREMENTS.md) → [项目当前状态](../README.md#当前状态)。
2. 集成固件：[宿主集成指南](INTEGRATION.md) → [ESP-IDF 示例](../examples/host_demo/) → [公开商店 API](../core/include/os_store.h) 和 [PAL 契约](../core/include/os_pal.h)。
3. 开发应用：[应用开发指南](APP_DEV.md) → [应用包规范](PACKAGE_SPEC.md) → [OneSim 设计](ONESIM_DESIGN.md)。
4. 开发原生库：[OneNB 规范](ONENB_SPEC.md) → [OneAPI 契约](ONEAPI_SPEC.md) → [应用开发指南](APP_DEV.md)。
