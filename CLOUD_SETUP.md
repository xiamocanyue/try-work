# 云端环境准备

## 仅阅读代码与面试讨论

不需要安装全部第三方库，也不需要模型。先阅读根目录笔记与两个子项目 README，再按问题定位源码。

## mini_llama：无模型的 CPU 构建

需要 CMake 3.18+、C++17 编译器和常规构建工具。以下命令在本仓库根目录执行：

```sh
cmake -S m_mini_llam -B m_mini_llam/build-cpu \
  -DMINI_LLAMA_CUDA=OFF -DMINI_LLAMA_BUILD_TESTS=OFF
cmake --build m_mini_llam/build-cpu --parallel 2
```

编译不需要模型。不要直接将完整 CTest 作为这个源码快照的验收步骤：多个测试会读取 `models/tiny/`，本仓库按要求没有上传这些文件。需要模型验证时，再另行获取模型、配置和分词器，并启用 `MINI_LLAMA_BUILD_TESTS`。这些资产仍应保持 Git 忽略。

CUDA 源码已保留，但上述步骤不验证 CUDA。

## effective_log：恢复第三方依赖

保留了 `effective_log/vcpkg.json`，依赖为 fmt、zlib、zstd、protobuf、cryptopp。没有上传 vcpkg 源码、副本历史或缓存，也没有上传原来的 `.gitmodules`；这里采用普通克隆恢复依赖。

先确认环境具备 Git、C++17 编译器、CMake、Ninja 或 Make，以及 vcpkg 所需的 curl、zip、unzip、tar、pkg-config 等工具。按 vcpkg 错误提示补充平台工具。

```sh
git clone https://github.com/microsoft/vcpkg.git effective_log/third_party/vcpkg
git -C effective_log/third_party/vcpkg checkout 046e26fa23482d52cb5053291f223213b12ed605
./effective_log/third_party/vcpkg/bootstrap-vcpkg.sh -disableMetrics
cmake -S effective_log -B effective_log/build \
  -DEFFECTIVE_LOG_BUILD_TESTS=ON
cmake --build effective_log/build --parallel 2
ctest --test-dir effective_log/build --output-on-failure
```

vcpkg 版本固定为本地依赖副本在导出时使用的提交。项目 CMake 会自动发现这个目录下的 vcpkg toolchain，并根据 manifest 准备依赖。网络受限时，需要在云端配置中允许相应依赖下载站点。此处是按现有构建配置整理的恢复步骤，尚未在新的 Codex Cloud 环境中运行验证。
