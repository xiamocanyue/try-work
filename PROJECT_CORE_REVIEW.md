# 两个项目的六项核心实现复习

核对范围：当前工作区的 CUDA Softmax、GQA、KV Cache、异步队列、双 mmap 缓存和扩容实现，以及对应测试源码、CMake 注册和已有报告。此次为源码与证据核对，没有重新编译或运行 GPU、ASan、TSan 测试，也没有修改生产代码。

本文件中的“检查已实现”“测试存在”“历史记录通过”分别描述不同证据，不能互相替代。

## 先注意版本和测试证据

1. 当前 cuda_attention.cu SHA-256 为 `d7855b2fcf207cc41b0b5db0ed5bee8eed2428ae9cd4efb425c568399b27f057`，与 TEST_REPORT.md 第 20、24 节记录的 attention 文件一致。这只能关联这个文件，不能证明整个当前工作区都与当时的构建一致。
2. result/cpu_test_20260915_121718.md 保留了 CPU CTest 7/7 的历史输出。
3. GPU 2/2、18 组 GQA 边界组合、memcheck，以及之后真实 Qwen2 与 racecheck/synccheck 的结果来自 TEST_REPORT.md 的历史核对记录。当前 result/ 仅看到两份 CPU 报告，没有相应 GPU 原始日志，不能称为本次重跑通过。
4. effective_log/Resolve.md 第 63 行写明：活动计数和停止标记已移入 queue_mutex_，18/18 测试通过。但当前 effective_sink.cpp 的 active_workers_.fetch_sub(1) 和 is_stop_.store(true) 仍在队列锁外，当前 test/CMakeLists.txt 也只注册两项测试，报告引用的 test/performance_results/ 当前不存在。这份较新记录不能直接证明当前源码已包含修复。
5. 当前 effective_sink.cpp SHA-256 为 `a3cb5078f1ab75313bf55879b8070cedbe2fde2780bcc238f245042913896461`。保留此指纹便于后续与原报告或其他工作区核对。

## 1. CUDA Softmax

### 数据结构

- 通用入口处理非空一维 F32 Tensor；设备缓冲包括输入 x、输出 y、一个 max 标量和一个 sum 标量。
- 通用 kernel 的固定 block 大小为 256，共享数组为 shared[256]。
- attention 内部 softmax 使用每个 head 对应的一行 score，长度为 pos+1；共享数组是 maxima[128]、sums[128]。
- 两种实现不是同一个入口。通用 CudaSoftmax 是三个 kernel，attention 内部 softmax 在 AttentionReduceKernel 中分阶段完成，并继续计算 V 加权输出。

### 关键函数与计算

- src/cuda_ops.cu：CudaSoftmax → GetMaxForSoftmaxKernel → GetExpForSoftmaxKernel → SoftmaxKernel。
- 第一个 kernel 用单 block 跨步遍历数据，求 max；第二个 kernel 也用单 block 计算 exp(x-max) 并求和；第三个 kernel 用多个 block 逐元素除以 sum。
- 公式：m=max(x)，e_i=exp(x_i-m)，s=sum(e)，p_i=e_i/s。
- src/cuda_attention.cu：AttentionReduceKernel 先并行归约 max，再归约有效位置指数和，最后按输出维度分工对 V 加权。

### 边界检查

- CudaSoftmax 的 Check1D 检查一维、非空；遍历用 i<n，输出归一化也检查 i<n。
- attention 通过 pos>=0 保证至少一个有效位置；空线程对 max 贡献 -Inf，对 sum 贡献 0，不计算不存在位置的指数。
- 普通 Softmax 不主动检查所有输入是否有限；当前实现不承诺处理全 -Inf、NaN、Inf 输入或任意全 mask 行。即使输入有限，也仍需考虑上游溢出产生的非有限 score。
- 归约共享数组和树形归约依赖当前固定的 256/128 线程配置，不能只改 launch 大小就宣称适配。

### 同步与线程安全

- 每轮共享内存归约的 __syncthreads 在线程分支之外，要求整个 block 参与。
- 求和与最大值使用独立共享存储；每个有效输出位置由确定的线程写入。
- 通用 Softmax 的三个 kernel 按当前流顺序执行；下载结果使用同步拷贝。
- 这说明当前单次调用的计算组织，不等于同一个 Tensor/缓存可以由多个主机线程无约束并发修改。

### 测试依据和答题重点

- test/gpu_core_test.cpp 的 TestOps 用长度 129 的向量比较 CudaSoftmax 与 CPU Softmax；RequireClose 同时检查有限值和数值误差，使用 kFloatTolerance=2e-4。误差判断为绝对误差超过 tol 且 error/max(1,abs(expected)) 也超过 tol 才失败，不是所有元素都必须满足绝对误差 <=tol。
- attention softmax 的短序列与跨步边界由 18 组 GQA 组合间接覆盖，不能将它们描述为通用 CudaSoftmax 的 18 组独立测试。
- 原来的 attention 在线 softmax 已有最大值修正；问题是空状态 (-Inf,0) 合并时出现 -Inf-(-Inf)。最终以分阶段归约处理空线程，不是第一次增加减 max。

源码：[通用 Softmax kernels](m_mini_llam/src/cuda_ops.cu#L61)、[通用入口](m_mini_llam/src/cuda_ops.cu#L472)、[attention 内归约](m_mini_llam/src/cuda_attention.cu#L125)、[测试](m_mini_llam/test/gpu_core_test.cpp#L299)。

## 2. GQA

### 数据结构

- Q：[H,d]；当前 K、V：[Hkv,d]。
- KV Cache：[L,S,Hkv,d]；score：[H,pos+1]；输出逻辑形状：[H,d]。
- host-input 入口返回二维 Tensor；device-input 入口实际返回长度 H*d 的扁平 CudaTensor，供下一次 Linear 使用。测试下载后需要 reshape 再与二维参考输出比较。

### 关键函数与计算

- CPU：ForwardAttention、MapQHeadToKvHead；按 query head 并行。
- GPU：CudaAttentionDecode / CudaAttentionDecodeDeviceInputs → AttentionScoresKernel → AttentionReduceKernel。
- kv_head = q_head / (H/Hkv)，采用整数除法。例如 H=4、Hkv=2，Q heads 0/1 对应 KV head 0，Q heads 2/3 对应 KV head 1。
- AttentionScoresKernel 的 grid=[H,pos+1]，每个 block 128 个线程分工 head_dim 的点积，树形求和，线程 0 写一个 score。
- AttentionReduceKernel 每个 head 一个 block：softmax 后对历史 V 加权。只读 0..pos，因果约束由访问范围实现。

### 边界检查

- 检查缓存已分配、layer 和 pos 范围、H/Hkv/d 为正、H%Hkv==0，以及缓存的 Hkv、d 与输入参数一致。
- host-input 检查 Q 的二维 shape；device-input 检查 Q 元素数和设备，以及缓存设备。
- kernel 中按 head、position、head_dim 范围防止无效访问。提前返回的 head/position 条件对整个 block 一致，不让部分线程绕开同步。
- 未完整检查：入口单独传入的 max_seq_len 与缓存实际 GetMaxSeqLen 是否一致；索引步长使用了该传参，因此调用方必须保持一致。
- attention 文件定义了 GetAndCheckMul，但当前 attention 分配路径没有调用它，不能据此宣称 score_size / out_size 已实现完整溢出保护。

### 同步与线程安全

- score 的每个元素由一个 block 写，输出的每个维度有明确线程归属；GQA 的 KV 共享是只读复用，不是多个线程同时改写同一个 KV。
- 当前两个 attention kernel 后都调用 cudaGetLastError 和 cudaDeviceSynchronize，能暴露运行时错误并保证顺序，也带来同步开销。
- 不自动保护外部 KV Cache 的并发写入；共享同一上下文并发推理需要另行设计同步和请求隔离。

### 测试依据和答题重点

- gpu_core_test 固定 H=4、Hkv=2、layer=1，比较 CPU 独立 AttentionReference 与 host/device 两个 CUDA 入口。
- head_dim={7,128,129}，pos={0,4,126,127,128,256}，共 18 组，覆盖空线程、128 边界以及跨步循环。
- 该 GQA 比较实际使用 kQuantTolerance=2e-3，尽管此处输入为 F32。它沿用 RequireClose 的绝对/缩放误差判定，不能将别处更小的误差数字作为这项测试的统一通过标准。
- head_dim=7 对独立 attention 算子合法，不表示完整模型的 RoPE 支持奇数 head_dim；RoPE 另有正偶数约束。
- 没有看到覆盖所有非法 head 比例、错误设备和错误 stride 的系统性 GPU 负例，不能把参数检查存在等同于负例均已测过。

源码：[校验和 kernel](m_mini_llam/src/cuda_attention.cu#L28)、[CPU 映射](m_mini_llam/src/forward.cpp#L479)、[测试](m_mini_llam/test/gpu_core_test.cpp#L400)。

## 3. KV Cache

### 数据结构

- CPU KVCache：两个 Tensor，keys、values，底层是连续 vector<float>。
- GPU CudaKVCache：两个 CudaTensor，内部通过 CudaDeviceBuffer 管理显存；保存层数、容量、KV head 数、head_dim、device_id。
- 都按 [L,S,Hkv,d] 连续存储 F32；权重量化不意味着 KV 也量化。
- 元素偏移：(((layer*S)+pos)*Hkv+head)*d+dim；GPU 字节偏移再乘 sizeof(float)。

### 关键函数与计算

- CPU：构造分配、Write、GetKeyPtr、GetValuePtr。
- GPU：Reset、Write、WriteDevice、ReadKey/Value、ReadKeyHead/ValueHead、Clear。
- Write 从 host 拷贝；WriteDevice 从 device 拷贝，避免该次 KV 写入绕回 CPU。
- 前向中先对 Q/K 做 RoPE，再写入 K/V，随后计算当前位置 attention。历史 Q 不参与当前查询，因此不缓存。
- 缓存复用历史 token 每一层的 K/V，避免重新执行历史 token 的前向；当前 Q 仍需读取历史 K/V，因此单步 attention 随上下文增长。

### 边界检查

- CPU 检查 cache/input 的维数、K/V shape 一致、layer/pos/head 范围，以及输入 head 数和维度匹配。
- GPU Reset 检查各维正数；索引方法检查已分配与索引范围；WriteDevice 检查元素数和设备。
- GPU slot/head 偏移使用 GetAndCheckMul 等检查部分乘法、加法溢出；CudaTensor 也检查 shape 元素数乘积。
- 不能宣称所有容量运算均有保护：CudaTensor 的 element_num*sizeof(float) 等字节乘法仍需核对，CPU 若干 stride 在 int 相乘后才转 size_t。
- 缓存容量是预分配的 max_seq_len，不是自动增长容器。Empty 表示未分配，不表示“当前没有历史 token”；目前没有逐 slot 已写入有效性标记，调用顺序须保证 0..pos 已正确填充。

### 同步与线程安全

- CPU/GPU KVCache 自身都没有 mutex；正常路径按单个上下文的顺序前向调用，写当前 KV 后再读历史 KV。
- 当前使用 cudaMemcpy，不是多流异步拷贝与 event 调度方案。
- 每个请求应拥有独立的可变上下文；不能让多个请求无同步共用同一缓存和 pos。
- GPU Clear 会通过零 Tensor 上传清零整个缓存，并不是 O(1) 地重置逻辑长度。

### 测试依据和答题重点

- core_cpu_test 的 TestBatchAndKvCache 检查 key/value 与 head 读取、非法 position 拒绝。
- kv_cache_test 连续前向两个 token，检查不同位置的 key 不同、token_history 保留，以及每步 logits 的首元素有限；它没有检查整个 logits 向量。
- gpu_core_test 检查 host 写入和当前位置 device 写入、读回、Clear，以及与 attention 的组合结果。
- 这些不是多请求并发测试，也不是长上下文显存稳定性测试。

源码：[CPU 缓存](m_mini_llam/src/kv_cache.cpp#L28)、[GPU 缓存](m_mini_llam/src/cuda_kv_cache.cpp#L63)、[CPU 测试](m_mini_llam/test/core_cpu_test.cpp#L219)、[多 token 测试](m_mini_llam/test/kv_cache_test.cpp#L68)。

## 4. 异步队列

### 数据结构

- 第一阶段：deque<PendingLogMsg>、queue_mutex_、queue_cv_、work_threads_，默认 10 个 EffectiveSink 自建线程。
- PendingLogMsg 以 string 拥有正文和源码位置字符串，避免异步任务依赖调用栈内临时正文的寿命。
- 第二阶段：MthreadPool 的 queue<std::function<void()>>、task_mutex_、task_cv_；Executor::AddRunner 创建 Runner(1)。
- active_workers_、is_accepting_、is_stop_、is_running 用于当前队列活动与生命周期状态。

### 关键函数与调用链

- 业务线程：VariadicLogHandle::CreateAndSendLogMsg（正文 fmt::vformat）→ SendLogMsg → EffectiveSink::Log → PendingLogMsg 入队。
- 日志线程：CreatAndAddThread 中 wait / pop / active++ → 释放队列锁 → ThreadWork → active-- / notify。
- ThreadWork：Protobuf 序列化在 mutex_ 外；压缩、加密、主缓存写入、扩容和交换在 mutex_ 内。
- 文件任务：PostSlaveTaskToWork → POST_TASK → Executor::PostTask → MthreadPool::PostTask/AddTask；Runner 工作线程在队列锁外 task()。
- Submit 用 packaged_task/future 传结果；WAIT_TASK_IDLE 是向单线程 Runner 排入空任务并等待其 future，只保证此前任务执行到该点。

### 边界检查和语义

- Log 在入队前检查运行/停止/接收状态，并在 queue_mutex_ 内再次检查 is_accepting_。
- 消费者使用 !queue.empty() || is_stop_ 谓词；条件不满足时 wait 解锁并阻塞，醒来重新持锁检查。
- 队列为空且停止才退出，避免对空队列 front/pop。
- 目前无队列容量上限、背压、丢弃计数或错误返回接口；入队返回不代表完成处理或文件写入。
- 多消费者不保证处理完成顺序。普通日志工作线程未统一捕获处理异常，active_workers_ 也不是异常作用域守卫。

### 同步与线程安全：必须保留的限制

- queue_mutex_ 保护消息队列；mutex_ 保护共享处理资源；Runner 的队列锁是另一把锁。
- 当前 active_workers_.fetch_sub 在 queue_mutex_ 外，而 Flush 在持 queue_mutex_ 时检查 queue.empty() && active==0。
- 漏通知窗口示例：Flush 看到 active=1；工作线程在它真正进入 wait 前 active-- 并 notify；Flush 随后进入阻塞，此后没有新通知。atomic 保证单个计数访问安全，但不能封闭“检查条件到阻塞”的窗口。
- is_stop_ 在队列锁外设置，工作线程等待同样存在检查与通知错开的窗口；并发 Stop/Flush 的完整协议也没有由单个原子变量自动保证。
- 通用 MthreadPool::Stop 是立即停止，不承诺排空 tasks_，与 EffectiveSink::Stop 的先 Flush 再停止语义不同。

### 测试依据和答题重点

- 当前 CTest 注册 basic-effective-log 和 order-compress-crypt 两项。
- 基础测试执行 Log → Flush → Log → Flush → Stop → Log，但主要断言只有日志文件存在且非空；DecodeLog 的结果为空也没有显式判失败，未检查逐条内容、数量及 Stop 后拒绝的消息是否缺席。
- test_effective_sink_queue_benchmark 比较提交与端到端耗时，不是完整性/并发正确性证明；不能用吞吐结果证明无线程竞争。
- Resolve.md 中“修复后 18/18 和 480 批次”属于当前源码未对应上的另一份记录，需找到相同源码和原始结果后再采用。

源码：[队列和线程](effective_log/sinks/effective_sink.h#L47)、[消费循环](effective_log/sinks/effective_sink.cpp#L104)、[Flush](effective_log/sinks/effective_sink.cpp#L228)、[基础测试](effective_log/test/test_basic_effective_log.cpp#L80)。

## 5. 双 mmap 缓存

### 数据结构

- master_cache_、slave_cache_：两个 unique_ptr<MMapAux>，不是两块普通 vector，也不是两个额外线程。
- is_slave_free_：表示从缓存可交接；对象后备文件名固定为 master_cache / slave_cache，角色随指针交换。
- 缓存内保存 ItemHead + 密文；写 .log 时前面追加 ChunkHead，其中包含数据块长度和公钥字段。

### 关键函数与状态流程

1. ThreadWork 在 mutex_ 内 WriteToCache，先 Push ItemHead，再 Push 密文。
2. 写入后 NeedCacheToFile 检查主缓存使用率 >0.8，且从缓存空闲。
3. 标记从缓存忙、SwapCache 交换指针；解锁后提交 CacheToFile 函数任务。
4. 单线程 Runner 读取从缓存 Data，写 ChunkHead 和 payload，flush 后 Clear 并标记空闲。
5. 显式 Flush 等待日志处理，必要时由调用线程用 TrySwapCacheForFlush 交换未达到阈值的数据，再等待 Runner。

### 边界检查

- TrySwapCacheForFlush 在 mutex_ 内检查从缓存空闲且主缓存非空。
- CacheToFile 在锁外先检查 is_slave_free_ 和 slave_cache_->Empty()，随后才获取 mutex_；不能仅凭 atomic 标志就宣称全部状态检查和指针交换组成原子事务。
- 80% 是交换阈值，不是硬容量限制。从缓存忙时，主缓存继续接收数据，可触发扩容；单条大日志也可能先扩容再检查交换。
- WriteToCache 未检查两次 Push 的返回值；若记录头写入后 payload 失败，没有整条记录提交/回滚协议。
- 文件 write/flush 后未系统检查流错误，仍会清空从缓存，当前不能保证 I/O 失败时无日志丢失。

### 同步与线程安全

- SwapCache 自身不加锁；普通运行路径由调用者持有 mutex_，避免原来同一线程重复获取非递归锁的问题。
- CacheToFile 的文件 write/flush 也持有相同 mutex_，因此文件写入与主缓存写入、扩容不能完全并行。
- 正文格式化和后台 Protobuf 序列化可能并行，主要共享处理链仍串行。
- 定时调度线程只投递旧日志清理，真正清理由同一个 Runner 执行；不是定时刷缓存。
- 周期任务捕获 this，当前 Sink::Stop 未取消它；两个 Sink 的固定 mmap 文件名也不提供实例隔离。这些生命周期/实例边界不能由单 Sink 的 mutex_ 解决。

### 测试依据和答题重点

- 当前基础测试证明力有限，未明确断言跨 80% 阈值交换、从缓存忙时继续写入、两轮交接后的逐条完整性。
- 历史死锁修复与浮点占用率修复记录存在，但不能将该历史记录扩大为当前所有 Flush/Stop 竞态都已解决。
- 当前可主张指针交换交接、缓存复用和批量写出，不能主张整条链路零拷贝、完全并行或严格有序。

源码：[写缓存与交换](effective_log/sinks/effective_sink.cpp#L128)、[刷文件](effective_log/sinks/effective_sink.cpp#L192)。详细线程图见 [THREAD_MODEL.md](effective_log/THREAD_MODEL.md)。

## 6. mmap 扩容

### 数据结构

- MMapHeader：uint32_t magic、uint32_t size；size 为已用 payload 长度。
- capacity_ 为 size_t，包含映射头；另有 file_fd_、page_size_、mmap_data_head_、file_path_。
- 新建文件默认整体映射容量约 512 KiB；已有缓存按文件大小映射，检查 magic 和已用长度是否落在容量内。

### 关键函数与调用链

```text
日志工作线程持 mutex_
  ThreadWork → WriteToCache → MMapAux::Push
    new_size = old_size + data_size
    如果 new_size + sizeof(header) > capacity_
      Reserve(new_size * 2)
        按页对齐 payload + header
        ftruncate 扩大缓存文件
        munmap 解除旧映射
        mmap 建立新映射
    重新取得 header 和 Data 地址
    memcpy 追加数据
    更新 header->size
```

- 容量向上对齐：ceil((payload+header)/page_size)*page_size。
- 运行中的扩容由写主缓存的同一个日志工作线程同步完成；初始化映射则由构造 Sink/MMapAux 的调用线程完成。
- 新映射不保证地址不变，Push 在 Reserve 后重新取指针。调用方不能跨扩容长期保留旧 Data 指针。

### 边界检查与失败行为

- 检查非零长度时 data 非空、映射头存在、Reserve 返回状态、映射失败；Reserve 检查 ftruncate、munmap、mmap 的结果。
- GetRatio 使用浮点除法，分母为 capacity-header，避免原来的整数除法阈值失效。
- 缺失完整的 old_size+data_size、new_size*2、页对齐运算的溢出检查，以及超过 uint32_t 长度字段的拒绝。
- mmap 失败发生在旧映射解除之后，当前没有恢复旧映射的回滚路径，不能称为强异常保证。
- MMapAux 返回失败不等于上层会感知：当前 WriteToCache 忽略 Push 的结果。

### 同步与线程安全

- MMapAux 自身没有 mutex；在正常 Sink 路径里，外层 mutex_ 保护写入、扩容与文件读取关键区。
- MAP_SHARED 只决定映射修改的共享/回写属性，不提供线程或进程互斥；不同实例不能靠各自 mutex_ 协调同一后备文件。
- 映射区是缓存文件；Runner 使用 ofstream 写的是最终 .log 文件。memcpy 写缓存与最终文件追加是两次不同操作。
- 当前无 msync/fsync 协议；ofstream.flush 也不能当成已经保证断电持久化。

### 测试依据和答题重点

- test_mmap.cpp 仅追加几段短字符串并打印，不强制触发扩容，没有前后字节一致性断言，也未被当前 CTest 注册。
- 因此不能说“已有 mmap 扩容回归测试通过”；当前主要证据是源码实现。
- 后续应补：跨容量多轮扩容后字节一致、页边界、单条大记录、重新打开读取、系统调用失败传播和长度溢出拒绝。

源码：[映射结构](effective_log/mmap.h#L5)、[Push/Reserve](effective_log/mmap.cpp#L135)、[现有示例](effective_log/test/test_mmap.cpp#L9)。

## 测试证据速查

| 主题 | 当前可见测试/记录 | 能说明什么 | 不能说明什么 |
| --- | --- | --- | --- |
| 通用 CUDA Softmax | gpu_core_test 的长度 129 CPU/CUDA 比较 | 该非整 block 长度样本的有限值与误差比较 | 任意非有限输入、所有长度或性能扩展性 |
| GQA | 18 组 head_dim/pos 组合，host/device 两入口 | 短序列、128 边界和跨步循环的参考比较；历史 GPU PASS 记录 | 任意 head 比例、全部非法参数、多请求竞争 |
| KV Cache | core_cpu_test、kv_cache_test、GPU 写读回/Clear | 索引使用、两个 token、多条有效 slot 读写及与 attention 组合 | 长上下文压测、所有 logits 有限、多请求并发 |
| 异步队列 | 当前两个 CTest；基础调用序列 | 基础文件生成和压缩/加密顺序样本 | 高并发完整性、所有漏唤醒、异常恢复 |
| 双缓存 | 基础流程与历史修复说明 | 主从交接方案已实现 | 阈值/忙缓存/多轮交换有专门强断言覆盖 |
| mmap 扩容 | 短字符串打印示例，未注册 CTest | 示例追加入口存在 | 扩容、错误回滚和容量溢出已验证 |

GPU memcheck 主要检查设备内存访问；racecheck 主要检查共享内存访问风险；synccheck 检查同步使用。CPU ASan 检查内存错误，不能替代 TSan 或条件变量协议分析。任何 sanitizer 通过都不能单独证明浮点数学结果正确。

## 目前优先补齐的内容

1. 找到与 Resolve.md 最新结果一致的源码和原始日志，确认修复是否未同步到此工作区；当前先按源码保留 Flush/Stop 漏唤醒风险。
2. 为日志端到端添加逐条内容、数量、唯一序号和 Stop 后拒绝断言；增加超时约束的反复 Flush/Stop 并发测试。
3. 为 mmap 增加真正跨容量的断言测试和失败传播；让 WriteToCache 检查 Push 并处理半条记录。
4. 补 GPU 非法参数、max_seq_len 一致性、容量运算溢出及非有限输入的契约/测试。
5. 再处理生命周期取消、实例缓存文件隔离，以及在明确缓存所有权后缩短文件 I/O 持锁时间。未完成这些修改之前，不扩大稳定性或吞吐结论。
