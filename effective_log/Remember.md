# effective_log 项目面试题与模拟回答

这份文档按面试难度和出现频率排序。每道题后给出一段可口述的参考回答，并标出涉及的文件和函数。回答按当前代码与实测结果编写，不应把未完成的设想说成已有能力。

## 一、项目概览与个人贡献

### 1. 请用两分钟介绍这个项目。

- 模拟回答：这是一个 C++17 的结构化异步日志库。日志先通过 `LogHandle` 进入队列，由后台工作线程完成 protobuf 序列化、zstd 压缩、AES-CBC 加密，再写入双 mmap 缓存和轮转日志文件。它还提供解码辅助代码，用于把密文还原成可读日志。我会重点讲异步化降低业务线程延迟、mmap 缓存减少文件 IO 阻塞，以及压缩与加密的执行顺序。
- 涉及代码：`readme.md`、`sinks/effective_sink.cpp::EffectiveSink::Log`、`::ThreadWork`、`formatter/effective_formatter.cpp::EffectiveFormatter::Format`、`mmap.cpp::MMapAux::Push`。

### 2. 为什么做这个项目？

- 模拟回答：普通日志库通常只解决格式化和文件输出，这里把结构化、压缩、加密和异步写入串成一条可验证的数据流。我想解决业务线程不应被文件 IO 、压缩和密码计算长时间占用的问题。
- 涉及代码：`sinks/effective_sink.cpp::EffectiveSink::Log`、`context/executor.cpp::Executor::ExecutorTime::AddRepeatTimeTask`。

### 3. 一条日志从调用到文件经过什么阶段？

- 模拟回答：宏或 `LogHandle::CreateLogMsg` 先构造 `LogMsg`，`SendLogMsg` 调用 sink 的 `Log` 入队。工作线程取出 `PendingLogMsg`，`ThreadWork` 先用 `EffectiveFormatter` 生成 protobuf，再用 `ZstdCompression` 压缩，用 `AESCrypt` 加密，以 `ItemHead` 帧格式写入 master mmap。超过阈值后交换 master/slave，后台任务把 slave 写成带 `ChunkHead` 的日志文件。
- 涉及代码：`log_handle.cpp::LogHandle::CreateLogMsg`、`::SendLogMsg`、`sinks/effective_sink.cpp::EffectiveSink::ThreadWork`、`::CacheToFile`、`read_log/decode_log.h::DecodeLog`。

### 4. 异步化解决了什么？代价是什么？

- 模拟回答：调用方只做参数拷贝和入队，因此避免在业务线程中同步序列化、压缩、加密和文件写入。代价是队列内存、工作线程、刷新等待和系统关闭时的排空逻辑。所以我会分别报告入队延迟和端到端吞吐，不把两者混为一个数字。
- 实测：现有 benchmark 入队约 118k logs/s，端到端约 10.8k logs/s，直接同步约 23.1k logs/s。

### 5. 项目的核心创新点是什么？

- 模拟回答：这不是创新加密算法，而是把结构化日志、流式压缩、加密、双缓存和异步调度组合起来。双 mmap 使正在写入的 cache 与正在落盘的 cache 可以交换，但它的持久化和崩溃恢复边界仍需更严格测试。

### 6. 你如何证明这个项目不只是“能打印日志”？

- 模拟回答：我会展示可解码的文件格式、加密后可还原的端到端测试、CTest 回归、ASan 构建，以及异步与直接同步的指标对比。代码里 `ChunkHead` 和 `ItemHead` 也说明这是一个有明确协议的日志存储组件。

## 二、异步队列与生命周期

### 7. `EffectiveSink::Log` 如何保证线程安全？

- 模拟回答：它先检查 `is_stop_`、`is_running` 和 `is_accepting_`，然后获取 `queue_mutex_`，在锁内再次检查 `is_accepting_`后才把消息放进 `task_queue_`。这个双重检查使 `Stop` 与 `Log` 并发时，关闭后不会再插入新任务。但我还会注意到 `PendingLogMsg` 构造会复制字符串，这是异步所需的所有权转移。
- 涉及代码：`sinks/effective_sink.cpp::EffectiveSink::Log`、`sinks/effective_sink.h::PendingLogMsg::PendingLogMsg`。

### 8. 工作线程如何退出？

- 模拟回答：`CreatAndAddThread` 创建的每个线程在 `queue_cv_` 上等待。如果队列为空且 `is_stop_` 为 true，线程退出；如果还有任务，会先取出任务并处理完。`Stop` 设置停止标志、通知所有线程并 join，保证不留下使用 `this` 的后台线程。
- 涉及代码：`sinks/effective_sink.cpp::EffectiveSink::CreatAndAddThread`、`::Stop`。

### 9. `Flush()` 和 `Stop()` 的职责有什么不同？

- 模拟回答：当前采用方案 B。`Flush()` 只等待已接收任务完成并将 cache 落盘，之后仍可调用 `Log()`。`Stop()` 先把 `is_accepting_` 设为 false，再排空队列、最后刷盘、设置 `is_stop_` 并 join 线程。析构时只调用 `Stop()`。
- 涉及代码：`sinks/effective_sink.cpp::EffectiveSink::Flush`、`::Stop`、`::EffectiveSink` 析构函数；测试文件：`test/test_basic_effective_log.cpp::TestEndToEndFlow`。

### 10. 为什么 `Flush()` 不能简单地设置 `is_accepting_=false`？

- 模拟回答：那样会把普通的“刷盘”变成一次性的“关闭”。如果业务中途调用 `Flush()`，后续日志会被静默丢弃。所以当前把关闭接收放到 `Stop()`，并用 `Log -> Flush -> Log -> Flush -> Stop -> Log` 回归保证行为。

### 11. 如果 `Flush()` 与 `Log()` 同时发生，会丢日志吗？

- 模拟回答：对于 `Flush()` 开始时已经入队的任务，它会等待工作线程完成。并发 `Log()` 是否被本次 flush 等待，取决于它在队列锁上与 flush 的时序；无论如何，只要没有调用 `Stop()`，它都可以后续被处理。要定义更强的语义，需要在 flush 开始时为队列设置一个快照或 generation 标记。

### 12. `Stop()` 为什么要幂等？

- 模拟回答：幂等让析构函数、业务关闭钩和测试都可以安全重复调用。第一次 `Stop()` 完成状态切换和线程回收，后续调用只返回而不再访问已关闭的资源。

### 13. 如何避免队列无限增长？

- 模拟回答：当前 `task_queue_` 是无界 `deque`，高速生产者可能耗尽内存。生产环境应增加最大队列长度，并明确满队时是阻塞、丢弃、降级或返回错误。还要加入队列长度、丢弃数和处理耗时指标。

## 三、线程池与定时调度

### 14. `MthreadPool` 的任务流程是什么？

- 模拟回答：`Start()` 根据 `count_` 创建工作线程，`AddTask()` 在 `task_mutex_` 保护下把 callable 放进 `tasks_` 并通知条件变量。工作线程在 `task_cv_` 上等待，取出任务后在锁外执行。`Submit()` 用 `packaged_task` 返回 future，适合 `WAIT_TASK_IDLE` 这类等待标记。
- 涉及代码：`context/thread_pool.cpp::MthreadPool::Start`、`::AddTask`、`::Stop`、`context/thread_pool.h::MthreadPool::Submit`。

### 15. `MthreadPool::Stop()` 会处理队列中剩余任务吗？

- 模拟回答：不会。当 `is_shutdown_` 设为 true 后，线程被唤醒并直接退出，队列中未取出的任务会被丢弃。所以 `EffectiveSink::Stop()` 不能先停它的全局调度线程，必须先等待并落盘日志队列。
- 涉及代码：`context/thread_pool.cpp::MthreadPool::Stop`、`::CreateThread` 中的退出条件。

### 16. 为什么使用两种线程池？

- 模拟回答：`EffectiveSink` 内部使用多个工作线程处理日志，`Executor` 的 `TaskRunner` 主要用来串行 cache 落盘和定时删除日志文件。两者职责不同，但存在线程和维护成本重复的问题；后续可考虑统一调度抽象。

### 17. 定时清理任务如何实现？

- 模拟回答：`ExecutorTime` 用 `priority_queue` 按 `future_start_time` 排序。日志 sink 在构造时提交重复定时任务，任务执行后通过 `CheckAndAddNext` 重新入队。`repeat_id_set_` 用来支持取消。
- 涉及代码：`context/executor.cpp::Executor::ExecutorTime::Start`、`::AddRepeatTimeTask`、`::CheckAndAddNext`、`sinks/effective_sink.cpp::EffectiveSink::EliminateTotalLogFileSize`。

### 18. 定时线程中有什么同步风险？

- 模拟回答：定时线程只在取出任务和重新排队时持有 `time_task_mutex_`，执行用户任务前会解锁，这个设计避免用户任务阻塞时定时器无法取消。但 `ExecutorContext::GetNewTag()` 在被调用时假设已持有锁，接口可读性不够，需用测试固定调用约定。

## 四、mmap 双缓存与文件协议

### 19. `MMapAux` 的文件布局是什么？

- 模拟回答：文件开头是 `MMapHeader`，包含 magic 和当前 payload size，后面是按页对齐的数据区。`Push()` 只在数据区追加并更新 size，`Reserve()` 用 `ftruncate` 扩容后重新 mmap。重启时 `Init()` 会校验 magic 和 size，尽量恢复未落盘的缓存。
- 涉及代码：`mmap.cpp::MMapAux::Init`、`::Push`、`::Reserve`、`::MapFile`、`mmap.h::MMapHeader`。

### 20. 为什么需要 master/slave 双缓存？

- 模拟回答：master 接受新日志，达到阈值后与空闲的 slave 交换，后台线程写 slave 时 master 可继续积累。它的目标是减少写入线程与文件 IO 的互相阻塞。前提是两个 cache 的所有权、交换和清空都有明确的锁粒度。
- 涉及代码：`sinks/effective_sink.cpp::EffectiveSink::ThreadWork`、`::SwapCache`、`::CacheToFile`、`::TrySwapCacheForFlush`。

### 21. `GetRatio()` 为什么容易出错？

- 模拟回答：`Size()` 和容量都是整数，如果先做整数除法，未满时会得到 0，阈值刷盘就不会触发。当前已修复为在除法前将分子和分母转为 `double`。同时还要处理空映射或容量只包含 header 的情况，避免除零。
- 涉及代码：`mmap.cpp::MMapAux::GetRatio`、`sinks/effective_sink.cpp::EffectiveSink::NeedCacheToFile`。

### 22. `ItemHead` 和 `ChunkHead` 分别解决什么问题？

- 模拟回答：`ItemHead` 为每个加密日志项提供 magic 和长度，解码时可以连续分割同一个 chunk 里的多条数据。`ChunkHead` 表示一次缓存落盘，包含 chunk 长度和写入方的公钥。这样可以在一个文件中顺序读取多个数据块。
- 涉及代码：`sinks/effective_sink.h::Detail::ItemHead`、`::ChunkHead`、`read_log/decode_log.h::DecodeChunkData`。

### 23. 如何处理 mmap 文件被截断或头部损坏？

- 模拟回答：初始化时先检查文件大小、magic 和 `header->size + sizeof(header)` 是否超过映射容量；不满足时重置为空 cache。生产版还应保留异常原文件、返回可观测的错误，并对每个 `ItemHead` 的 size 做边界校验，不能只在解码时相信文件。
- 涉及代码：`mmap.cpp::MMapAux::Init`、`read_log/decode_log.h::DecodeLog`、`::DecodeChunkData`。

### 24. `CacheToFile()` 如何保证文件分片？

- 模拟回答：`GetLogPath()` 根据日期、文件名和 `single_size` 选择当前文件，超过上限时创建新的 `.log` 文件。`CacheToFile()` 把 `ChunkHead` 和 slave 的字节一起写入，写完后 flush 并清空 slave。目前需要补强写入失败和并发分片的处理。
- 涉及代码：`sinks/effective_sink.cpp::EffectiveSink::GetLogPath`、`::CacheToFile`、`::EliminateTotalLogFileSize`。

## 五、结构化、压缩与解码

### 25. 为什么用 protobuf 而不是拼接字符串？

- 模拟回答：protobuf 为日志定义了结构化 schema，字段有固定类型和编号，可以避免分隔符、转义和字段增删带来的问题，也便于后续增加字段。代价是序列化成本、schema 版本管理和生成代码依赖。
- 涉及代码：`msg_protobuf/effective_msg.proto`、`formatter/effective_formatter.cpp::EffectiveFormatter::Format`。

### 26. `EffectiveFormatter::Format` 写入了哪些信息？

- 模拟回答：它把级别、当前毫秒时间戳、进程 ID、线程 ID、源码行号、文件名、函数名和日志正文写入 `EffectiveMsg`。这些字段让解码后既能显示人类可读日志，又能做追踪和聚合。
- 涉及代码：`formatter/effective_formatter.cpp::EffectiveFormatter::Format`、`msg_protobuf/effective_msg.proto::EffectiveMsg`。

### 27. zstd 流式压缩为什么要重置 context？

- 模拟回答：`ZstdCompression` 复用 `CCtx` 以避免每条日志重新创建压缩上下文，并在新的 master chunk 开始时调用 `ResetStream()`。同一个 chunk 内可利用之前的压缩状态；交换后必须重置，否则解压端无法按 chunk 边界正确还原。
- 涉及代码：`compress/zstd_compress.cpp::ZstdCompression::Compress`、`::ResetStream`、`::DeCompress`、`sinks/effective_sink.cpp::EffectiveSink::ThreadWork`。

### 28. 压缩失败时当前代码怎么做？

- 模拟回答：`Compress()` 返回 0 表示失败，`ThreadWork()` 记录错误并放弃当前日志。这保证不会将不完整数据写入文件，但也意味着错误日志可能丢失。生产化时应增加错误计数、重试或降级策略。

### 29. 解码器如何遍历文件？

- 模拟回答：`DecodeLog()` 先读取整个文件并校验 `ChunkHead` magic，然后按 chunk size 跳转。`DecodeChunkData()` 按 `ItemHead` size 遍历每条加密数据，`DecodeItemData()` 先解密、再解压、最后用 protobuf 解析并转成文本。目前解码器还应增加 chunk/item 长度的全部边界检查。
- 涉及代码：`read_log/decode_log.h::DecodeLog`、`::DecodeChunkData`、`::DecodeItemData`、`::DefaultDecodeFormat`。

## 六、加密方案与安全性

### 30. ECDH 在这里解决什么问题？

- 模拟回答：`GenECDHKey()` 生成 secp256r1 密钥对，日志写入方用自己的私钥和对方公钥计算共享密钥。`GenECDHAgreeKey()` 再用 SHA-256 对 ECDH 结果做派生，得到 AES-256 密钥。文件中保留写入方公钥，解码方用私钥还原同一把密钥。
- 涉及代码：`crypt/crypt.cpp::GenECDHKey`、`::GenECDHAgreeKey`、`sinks/effective_sink.cpp::EffectiveSink::EffectiveSink`。

### 31. 当前 AES 实现有什么限制？

- 模拟回答：当前按项目阶段决定保留 AES-CBC。`AESCrypt(std::string key)` 使用固定 IV，同一个密钥下重复明文块会有模式泄露，且 CBC 没有认证标签，无法检测密文被篡改。这是明确的后续改进项，不应宣称当前格式具备完整性保护。
- 涉及代码：`crypt/aes_crypt.cpp::AESCrypt::AESCrypt`、`::Encrypt`、`::Decrypt`。

### 32. 为什么要先压缩再加密？

- 模拟回答：压缩利用原始日志的重复模式，密文通常接近随机，再压缩几乎没有收益反而增加开销。现有 4000 行样本中，压缩后加密为 512 字节，加密后再压缩为 712584 字节，这支持先压缩的选择。
- 涉及代码：`test/test_order_compress_crypt.cpp::RunCompressThenEncryptBenchmark`、`::RunEncryptThenCompressBenchmark`。

### 33. 公钥和私钥在文件中如何使用？

- 模拟回答：写入方的公钥以十六进制字符写入 `ChunkHead::pub_key`，私钥不写入日志文件，解码方提供私钥后计算共享密钥。但字段是定长字缓冲区，解码时应按固定长度处理，不能把它当作以 `\0` 结尾的 C 字符串。

## 七、性能、容错与工程化

### 34. 如何设计日志 benchmark？

- 模拟回答：至少固定消息数、消息长度、线程数、编译类型和模型，分别测量入队时间、异步端到端时间、文件大小和 CPU 使用率。预热后多次运行，报告 p50/p95/p99 和置信区间。当前 benchmark 已能说明调用线程入队很快，但不足以证明端到端吞吐超过同步方式。
- 涉及代码：`test/test_effective_sink_queue_benchmark.cpp::BenchmarkQueuePath`、`::BenchmarkDirectPath`。

### 35. 如何解释异步 benchmark 的三个速度？

- 模拟回答：提交吞吐约 118k logs/s 只表示调用方放入队列的速度；端到端约 10.8k logs/s 包含工作线程、压缩、加密和刷盘；直接同步约 23.1k logs/s 是在同一调用线程直接做完全部处理的速度。因此异步方式改善了提交延迟，但当前配置的后台消费速度仍然是瓶颈。

### 36. 如何处理日志写入失败？

- 模拟回答：现在压缩或加密失败只会打印内部错误并放弃当前日志，`MMapAux::Push` 的返回值也需要被检查。生产日志库应提供错误计数、最后错误原因、可选的降级输出和阻塞/丢弃策略，不能静默丢失。

### 37. `SetFormatter()` 现在能做什么？

- 模拟回答：`EffectiveSink::SetFormatter` 目前是空实现，`EffectiveSink` 固定使用 `EffectiveFormatter`。这是已知限制，不应宣称可在运行时换格式器。后续可以在停止写入或持有独立锁时替换，也可以从公开接口中移除它。
- 涉及代码：`sinks/effective_sink.cpp::EffectiveSink::SetFormatter`、`formatter/formatter.h::Formatter`。

### 38. 为什么不建议现在做多实例共享 cache？

- 模拟回答：当前需求是单个日志 sink，没必先引入复杂的多实例协调。但也不能忽略固定 `master_cache`/`slave_cache` 文件名的风险：程序重启、测试并行或不同工作目录都可能引发冲突。我会把它降为后续优化，先保证单 sink 流程可靠。

## 八、测试与排障

### 39. 现有测试覆盖了哪些层次？

- 模拟回答：根 CMake 中的 CTest 目前注册了基础端到端测试和压缩/加密顺序测试；队列 benchmark 是可执行文件但还不是 CTest 回归项。此外还有 mmap、压缩、加密、protobuf 和上下文的单独测试源文件，后续可全部注册。
- 涉及代码：`CMakeLists.txt`、`test/CMakeLists.txt`、`test/test_basic_effective_log.cpp`、`test/test_order_compress_crypt.cpp`。

### 40. 为什么要用 ASan 和 TSan？

- 模拟回答：ASan 用于捕获越界、use-after-free 和释放后访问；对这个项目，解码边界、mmap 重映射和队列生命周期都适合 ASan。TSan 用于检查 `is_slave_free_`/cache 交换、队列和定时任务的数据竞争；它不能代替功能测试，也不适合用来做性能对比。

### 41. 基础端到端测试如何验证解码正确？

- 模拟回答：测试生成 ECDH 密钥对，用 sink 写入两条日志，`Flush()` 后再写一条并再次 flush，然后用对方私钥调用 `DecodeLog` 解密和解压。同时检查日志文件存在、大小非零，并在 ASan 下执行。
- 涉及代码：`test/test_basic_effective_log.cpp::TestEndToEndFlow`、`read_log/decode_log.h::DecodeLog`。

### 42. 测试通过但生产日志缺失，如何排查？

- 模拟回答：先分清是业务日志没有入队，工作线程没处理，还是 cache 没落盘。我会记录入队计数、消费计数、压缩/加密错误、`MMapAux::Push` 返回值和 `ofstream` 状态，然后用一个小队列与固定消息复现。

### 43. 如何测试文件截断和部分写入？

- 模拟回答：复制正常文件后，分别截断 `ChunkHead`、`ItemHead` 和密文数据，确认解码器返回可理解的错误而不是访问越界。还要测试错误魔数、过大 size、多 chunk 以及最后一条只写了一半的情况。

### 44. 如何做内存和并发压测？

- 模拟回答：使用多个生产线程同时调用 `Log()`，设置较小的 cache 阈值，持续运行并周期调用 `Flush()`。同时记录总条数、解码条数、队列高水位和丢失数，用 ASan/TSan 和超时检查死锁、数据竞争和内存错误。

## 九、工程化与未来演进

### 45. 为什么要把测试注册到 CTest？

- 模拟回答：只编译可执行文件不等于测试被自动执行。`enable_testing()` 和 `add_test()` 让新环境、CI 和开发者都能用同一条 `ctest --output-on-failure` 命令验证。测试还必须在失败时返回非 0，否则构建系统会误判为通过。
- 涉及代码：`CMakeLists.txt`、`test/CMakeLists.txt`、`test/test_basic_effective_log.cpp::main`。

### 46. 如何让库在外部项目中可复用？

- 模拟回答：现有 `effective_log_core` 已是静态库目标，下一步应增加 `install()`、export targets、公开头文件和最小 consumer 示例。同时用目标方式传递 fmt、zstd、Crypto++、protobuf、ZLIB 和 Threads 依赖，不让使用者手写每个库的头文件和连接选项。
- 涉及代码：`CMakeLists.txt::effective_log_core`、`target_link_libraries`。

### 47. 如何处理消息格式的兼容升级？

- 模拟回答：给 `ChunkHead` 和 `ItemHead` 增加版本和旗标，新版解码器根据版本选择解析路径，旧版格式保留兼容读取。protobuf 字段只增加不重用编号，并为压缩类型、加密参数和 nonce 预留协议字段。

### 48. 如果要支持多个 sink 或多个应用进程，你会怎么改？

- 模拟回答：先让 cache 路径成为 `Conf` 的一部分，默认放在日志目录并使用实例唯一名称；再用文件锁或原子 rename 实现进程级所有权。这是持久化协议和并发协议的问题，不应只在类内加一把互斥锁。

### 49. 如果要把它做成高可靠日志系统，最先补什么？

- 模拟回答：先定义丢失策略和持久化语义，包括队列满时、压缩失败、磁盘失败和异常退出时是阻塞、丢弃还是降级。然后完成文件边界检查、可认证加密、并发压测、指标和告警。最后才优化内存布局和写入吞吐。

### 50. 面试官说“异步比同步还慢”，你怎么回答？

- 模拟回答：如果比较的是端到端完成时间，当前 benchmark 确实可能得到这个结论，因为后台工作线程与互斥区仍然是瓶颈。异步的优势是把业务提交与重处理分开，不是保证单线程端到端吞吐更高。我会进一步测量多线程、不同消息长度和文件刷盘策略，再决定是调整线程数、缓存大小还是优化压缩/加密。

## 面试前的复习方式

1. 先用自己的话回答 1、3、9、20、31、32、35、40、49。
2. 再打开对应文件，能说清锁、队列、cache 交换和文件格式的边界。
3. 对性能数据同时说明测试机器、消息数、线程数、编译类型和指标定义，避免把入队速度说成落盘吞吐。
