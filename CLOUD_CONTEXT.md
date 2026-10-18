# 新云端聊天的接续说明

## 目标与范围

用户希望在本地电脑关机后，仍能从其他设备阅读这些 C++ 项目、围绕源码继续面试问答和维护学习笔记。采用 Codex Cloud，新聊天需要先阅读仓库内材料。

这份文件是项目接续说明，并非完整聊天导出。现有本地聊天没有随本次源码上传变成云端聊天。

## 阅读顺序

1. `README.md`、`CLOUD_SETUP.md`：上传范围及环境限制。
2. `resume.md`、`PROJECT_CORE_REVIEW.md`、`PERFORMANCE_TEST_PLAN.md`：问答、项目分析及测试计划。
3. `effective_log/readme.md`、`effective_log/Remember.md`、`effective_log/THREAD_MODEL.md`。
4. `m_mini_llam/README.md`、`m_mini_llam/Remember.md`、`m_mini_llam/change.md`。
5. 对应源码、测试与 Python 参考实现。

## 工作方式

- 用中文，围绕当前源码解释实现，并区分代码事实、文档中的既有测试记录和本次实际验证。
- 用户要求 logger 第三方库副本和 llama 模型不上传；保持根目录忽略规则。
- 当前快照包含导出时的工作区修改，不只是原子项目最后一次提交。
- 保留已有学习笔记；补充内容时避免覆盖原答案。
- 需要执行依赖模型的测试时，先说明并解决缺失资产，不把缺模型误判成计算逻辑错误。
- 将后续需要长期保留的结论写入仓库笔记，并提交修改。
