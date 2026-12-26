# ASan：异步日志缓冲区生命周期错误演示

这是一个故意包含内存错误的独立教学示例，使用本项目真实的 `MthreadPool`。它没有改动正式日志处理代码，没有注册到正常 CTest，也不把错误版运行失败当作普通测试通过。

## 能检查什么

ASan 通过编译插桩和运行库检测测试执行中发生的堆、栈、全局对象越界，释放后使用，以及重复释放、非法释放等问题；作用域/函数返回后访问与泄漏检测还受编译选项、平台和运行配置影响。它不能保证发现所有内存错误，也不直接证明没有死锁、数据竞争、未初始化读取或 GPU 设备内存错误。

来源：[Clang AddressSanitizer 官方文档](https://clang.llvm.org/docs/AddressSanitizer.html)。

## 本例如何出错

1. 生产者分配 64 字节的日志内容。
2. 把后台读取任务提交到项目的单工作线程池。
3. 任务先等待一个 promise/future 闸门，因此不会抢先读取。
4. 错误版只捕获裸指针；生产者释放内容后才打开闸门，后台线程必然读取已释放内存。
5. 修复版让任务捕获 `shared_ptr<char[]>`；生产者释放自己的引用后，任务仍保持数据存活。

闸门明确规定释放与读取顺序，不靠 sleep 碰运气。错误是 `heap-use-after-free`，不是数据竞争。本例是在模拟异步任务借用短生命周期数据的风险，并不表示正式 `PendingLogMsg` 当前存在这个缺陷；实际日志入队会持有字符串副本。

## 编译、运行并保存

需要支持 ASan 的 GCC/Clang、相应运行库和 Python 3.8+。脚本只使用标准库，不需要 fmt、Protobuf、压缩库或完整日志项目构建。为了保存带行号的栈，建议安装 `llvm-symbolizer`。

Linux，在仓库根目录运行：

```bash
python3 effective_log/test/asan_demo/run_demo.py --cxx clang++
```

Windows PowerShell，本次发现的 MSYS2 CLANG64 工具链示例：

```powershell
& 'C:\Program Files\python\python.exe' effective_log/test/asan_demo/run_demo.py --cxx 'C:\msys64\clang64\bin\clang++.exe'
```

每次执行会创建独立的 `results/时间戳-PID/`，保存编译命令、编译器版本、平台、源码 SHA-256 与快照、构建输出、错误版/修复版 stdout 和 stderr、各阶段退出码及 `REPORT.md`。可执行文件放在项目已忽略的 `build-asan-demo/` 下。

脚本先检查修复版退出 0 且校验和为 4864，再检查错误版非零退出并实际报告 `AddressSanitizer: heap-use-after-free`。脚本的 PASS 表示“预期故障被检测到，修复对照通过”，不代表全项目 ASan 测试通过。该实验关闭泄漏检测，只验证这一处生命周期错误。

## 怎么读报告

- `READ of size 1`：后台线程读取了一个已经释放的字节。
- `ConsumeLogPayload` 附近的文件行号：实际非法访问点。
- `freed by thread T0`：生产者释放该缓冲区的位置。
- `previously allocated by thread T0`：最初分配缓冲区的位置。
- worker/thread creation 栈：帮助把后台任务与线程创建联系起来。

先将访问、释放、分配三处源码串起来，再解释为什么后台任务的生命周期长于生产者持有的缓冲区；不能只背一条 sanitizer 错误名称。报告的具体措辞和线程编号可能随编译器、平台变化。

运行状态以 `results/` 下实际生成的 `REPORT.md` 为准。Windows 运行不能作为 Linux 实测证据；Linux 命令必须在对应环境另行执行。

## 本次实际运行记录（2026-11-02）

环境：Windows x64、MSYS2 CLANG64 Clang 21.1.8，已启用 ASan 并使用 llvm-symbolizer 输出源码行号。当前本机没有可用 WSL，配置的 Ubuntu 虚拟机连接超时，因此没有 Linux 实测结果。

| 模式 | 实际结果 | 退出码 |
|---|---|---:|
| `--bug` | `heap-use-after-free`，T1 读取已经由 T0 释放的 64 字节区域 | 86 |
| `--fixed` | `FIXED PASS: payload checksum=4864`，stderr 为空 | 0 |

[实际运行报告](results/20261102-151417-19584/REPORT.md)、[ASan 原始错误输出](results/20261102-151417-19584/bug.stderr.txt)、[结构化结果](results/20261102-151417-19584/result.json)。

本次源码中，非法读取在第 28 行，分配在第 36 行，释放在第 49 行；修复版第 63 行让任务持有所有权。报告自带匹配源码快照，后续源码变化时应以快照行号为准。首次构建因默认临时目录重命名受限而失败，失败记录也保留在 `results/20261102-151350-20788/`；改用独立构建目录保存临时文件后，完成上面的真实运行。
