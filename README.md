# try-work

C++ 项目与面试学习笔记的源码快照，供 Codex Cloud 和跨设备阅读使用。

## 内容

- `effective_log/`：日志库源码、Protobuf 定义及生成代码、测试、项目笔记。
- `m_mini_llam/`：C++ 推理引擎源码、可选 CUDA 实现、测试、Python 参考实现、项目笔记。
- `resume.md`：面试问答与学习笔记。
- `PROJECT_CORE_REVIEW.md`、`PERFORMANCE_TEST_PLAN.md`：项目分析及性能测试计划。
- `CLOUD_SETUP.md`：云端依赖恢复与构建步骤。
- `CLOUD_CONTEXT.md`：新云端聊天的项目接续说明。

本次上传保留当前工作区源码，包括两个子项目尚未提交的修改。两个原仓库的历史和 `.git` 配置没有合并进来。

## 有意排除

- `effective_log/third_party/vcpkg/` 第三方包管理器副本及其缓存；依赖清单 `vcpkg.json` 已保留。
- `m_mini_llam/models/` 全部模型资产，包括 tiny 模型、权重、分词器及相关配置。
- 构建目录、可执行文件、测试输出、运行缓存、编辑器配置和本机认证信息。
- 本地忽略的 `Resolve.md`、`TEST_REPORT.md` 和结果目录中的报告。

未包含模型，因此依赖模型文件的推理示例与测试需要另外准备资产。原子项目 README 中的测试记录为既有记录，不表示这个不带模型的上传副本已经通过相同测试。

## 在 Codex Cloud 中使用

连接本仓库创建云端环境，先阅读 `CLOUD_CONTEXT.md` 和 `CLOUD_SETUP.md`。源码阅读与问答不需要下载模型；先按说明构建 CPU 版本，按需恢复 logger 的依赖。

以后在同一个云端聊天中继续讨论。重要的源码或笔记更新应提交到 GitHub，便于其他聊天和设备获取。
