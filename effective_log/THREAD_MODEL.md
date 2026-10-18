# 日志库实际线程关系与双缓存调用链

依据当前工作区源码静态核对。以下说明针对正常运行的 EffectiveSink 日志路径，不将测试程序直接调用 MMapAux 的行为混入主链路；未执行新的吞吐测试或线程跟踪。

## 先明确线程归属

- 调用线程：执行日志正文的参数格式化、创建 LogMsg、复制为 PendingLogMsg 并入队。
- EffectiveSink 自建工作线程：默认 10 个，消费日志数据队列。取到消息的同一个线程依次执行 Protobuf 序列化、压缩、加密、写主 mmap 缓存；容量不足时，也由这个线程同步扩容和重新映射。
- 文件 Runner：Executor 创建的 MthreadPool(1)，只有一个工作线程，消费函数任务队列。执行 CacheToFile，将从缓存数据追加到最终 .log 文件，清空从缓存并标记为空闲；也执行投递到该 Runner 的旧日志清理任务。
- 定时调度线程：Context 中 Executor 的 ExecutorTime 使用单线程池 time_thread{1}。到期后向指定 Runner 投递清理任务，不直接执行压缩、扩容或 .log 文件写入。

默认单个 Sink 的主路径是 10 个日志工作线程和 1 个 Runner 工作线程；启用构造函数注册的周期清理后，另有 Executor 共用的 1 个定时调度线程。业务线程数量由调用方决定。

## 实际线程关系图

```mermaid
flowchart TD
    subgraph Caller["业务调用线程：可多个"]
        A["fmt::vformat：日志正文参数替换"] --> B["创建 LogMsg；调用 EffectiveSink::Log"]
    end
    B --> Q1["日志数据队列：deque&lt;PendingLogMsg&gt;<br/>queue_mutex_ + queue_cv_"]

    subgraph Workers["EffectiveSink 自建工作线程：默认 10 个"]
        C["持 queue_mutex_ 取一条消息，随后释放队列锁"] --> D["EffectiveFormatter：Protobuf 序列化<br/>使用 thread_local 缓冲"]
        subgraph Locked["以下步骤在同一个工作线程、同一段 mutex_ 临界区内"]
            E["共享 Zstd 压缩流 → AES 加密"] --> F["WriteToCache → 当前主缓存 Push"]
            F --> G["容量不足时同步 Reserve<br/>ftruncate → munmap → mmap"]
            G --> H["memcpy 追加记录头与密文，更新映射区长度"]
            H --> I["占用率超过 80% 且从缓存空闲时<br/>标记从缓存忙，并交换主从指针"]
        end
        D --> E
        I --> J["需要刷盘时，释放 mutex_ 后提交 CacheToFile 任务"]
    end
    Q1 --> C
    J --> Q2["Runner 函数任务队列：queue&lt;function&lt;void()&gt;&gt;<br/>task_mutex_ + task_cv_"]

    subgraph FileRunner["文件 Runner：MthreadPool(1)，单个工作线程"]
        K["取函数任务，释放 task_mutex_ 后执行"] --> L["CacheToFile：持 mutex_<br/>读取从缓存 → ofstream.write / flush"]
        L --> M["清空从缓存长度；标记从缓存空闲"]
        K --> N["其他任务：EliminateTotalLogFileSize<br/>按总容量清理旧 .log 文件"]
    end
    Q2 --> K

    subgraph Timer["Executor 全局定时调度线程：1 个"]
        T["等待定时任务到期，再向 Runner 投递清理任务"]
    end
    T --> Q2
```

图中的 Reserve 是条件执行；不需要扩容时，Push 直接继续 memcpy。自动交换条件不满足时，当前日志工作线程完成本轮处理，不提交新的刷盘任务。WriteToCache 分别 Push 记录头和密文，两次调用都会各自检查容量。

## 哪个线程执行哪一步

| 操作 | 实际执行线程 | 保护和说明 |
| --- | --- | --- |
| 正文占位符替换，例如 `value={}` | 调用日志接口的业务线程 | VariadicLogHandle 中先 fmt::vformat，随后才调用 Sink |
| 将日志复制为 PendingLogMsg 并入队 | 业务线程 | queue_mutex_ 保护日志消息队列 |
| 出队 | 任意一个 EffectiveSink 日志工作线程 | 持 queue_mutex_；取完消息即释放 |
| Protobuf 序列化 | 取到这条消息的日志工作线程 | mutex_ 外；输出缓冲为 thread_local |
| Zstd 压缩、AES 加密 | 同一个日志工作线程 | mutex_ 内；共享压缩上下文及输出缓冲 |
| 写入当前主 mmap 缓存 | 同一个日志工作线程 | WriteToCache → Push → memcpy，mutex_ 内 |
| 日志运行中的 mmap 扩容 | 同一个日志工作线程 | Push → Reserve → ftruncate / munmap / mmap，mutex_ 内同步执行 |
| 自动主从交换 | 触发条件的日志工作线程 | 写入后检查主缓存占用率和从缓存空闲状态，在 mutex_ 内交换 unique_ptr |
| 将 CacheToFile 入任务队列 | 上述日志工作线程 | 退出 mutex_ 临界区后 PostSlaveTaskToWork；提交不等于立即执行 |
| 将从缓存追加到最终 .log 文件 | 单线程 Runner 工作线程 | CacheToFile 在文件写入及 flush 期间仍持 mutex_ |
| 清空从缓存 | Runner 工作线程 | Clear 只将已用长度置零；不缩小映射容量或擦除全部数据 |
| 到期投递旧日志清理任务 | 定时调度线程 | 调度包装函数向指定 Runner PostTask |
| 清理旧 .log 文件 | Runner 工作线程 | 与该 Runner 的其他函数任务串行执行 |

## 扩容的完整同步调用栈

```text
某一个 EffectiveSink 日志工作线程
  ThreadWork                         持有 mutex_
    WriteToCache
      master_cache_->Push(ItemHead)   先写记录头
      master_cache_->Push(ciphertext) 再写密文
        若已用长度 + 新数据 + MMapHeader 超过 capacity_
          Reserve(new_size * 2)
            GetSetUpCapacity         将请求容量按系统页大小向上对齐
            ftruncate                扩大缓存文件
            Unmmap / munmap          解除旧映射
            MapFile / mmap           建立更大映射
        重新取得映射头和数据地址
        memcpy                       写入数据
        更新 header->size
    检查占用率和从缓存状态，必要时交换
  释放 mutex_
  必要时提交 CacheToFile
```

这里没有专门的“扩容线程”。扩容发生时，该工作线程暂时停在系统调用和重新映射过程中；其他需要 mutex_ 的日志处理和文件写入也会等待。

80% 是写入之后的交换触发阈值，不是硬容量上限。从缓存忙时主缓存仍会继续接收写入，可能触发扩容；单条大日志也可能在检查交换条件前，先在 Push 内触发扩容。

## 两个 mmap 缓存与最终日志文件

```text
密文输出缓冲
  → memcpy 到当前主 mmap 缓存
  → 交换主从 unique_ptr：不复制整块 payload
  → Runner 读取当前从缓存 Data()
  → ofstream.write 追加到最终 .log 文件
```

两个 MMapAux 的后备文件在构造时分别名为 master_cache、slave_cache，当前路径是相对工作目录；最终 .log 文件按 conf_.dir 生成。交换改变的是主从角色，物理缓存对象及其后备文件随指针一起交换角色。

因此，文件 Runner 是读取缓存映射区并写最终日志文件，不是负责将密文写入主映射区。MAP_SHARED 映射页的后备文件回写还涉及操作系统，不能将其与 Runner 的 .log 追加写入混为一谈。当前代码未调用 msync 或 fsync，不能将普通写入或 ofstream.flush 表述为已经保证断电持久化。

## 锁和实际并行范围

1. queue_mutex_：只保护 PendingLogMsg 队列的入队、出队及相关等待条件。
2. mutex_：串行保护压缩、加密、主缓存写入、运行中扩容、缓存交换，以及 CacheToFile 的文件写入。
3. Runner 内部 task_mutex_：只保护函数任务队列；执行 task() 时不持有这个队列锁，但 CacheToFile 自己仍会获取 Sink 的 mutex_。
4. 定时任务有单独的 time_task_mutex_ 和等待条件，不参与日志数据处理临界区。

正文参数格式化可由不同业务线程执行，后台 Protobuf 序列化也可以并行；共享 mutex_ 内的处理无法同时进行。双缓存提供角色交接与批量写出，但当前文件写入和主缓存写入仍竞争同一把锁，不能据此声称二者完全并行。日志处理也不保证严格按入队顺序完成。

## 初始化、Flush、Stop 的线程归属

- 构造：创建 Sink 的线程同步构造两个 MMapAux，先 open，再由 Init 执行必要的 ftruncate 和 mmap；恢复已有缓存时，也是构造线程决定交换并提交任务，实际 CacheToFile 仍在 Runner 执行。
- Flush：调用 Flush 的线程等待消息队列排空、活跃日志工作线程归零，再向 Runner 提交任务和空任务屏障；必要时由该调用线程在 mutex_ 内执行 TrySwapCacheForFlush。真正的文件写入仍在 Runner 工作线程执行。
- WAIT_TASK_IDLE：当前实现是在同一 Runner 后面排入空任务并等待其 future，用来等待此前任务执行到该位置，不代表永久停止接收新任务。
- Stop：调用线程停止接收、调用 Flush，然后设置停止标志并通知、join 日志工作线程。不能把 Stop 画成由日志工作线程执行全部收尾。
- 周期任务：当前构造函数注册的是旧文件容量清理，不是定时 Flush；Stop 中没有取消该周期任务，不能将现有 Stop 表述为已销毁所有 Executor 后台活动。

## 与简历术语的对应

- 生产者—消费者：描述消息或任务的提交和消费关系。业务线程向日志数据队列生产，日志工作线程消费；日志工作线程又向文件 Runner 生产函数任务，Runner 消费。
- 工作线程组：EffectiveSink 自己管理 10 个 std::thread、一个 deque 和条件变量，是固定工作线程消费日志数据的实现，不是直接创建了 MthreadPool(10)。
- 通用线程池：Executor 的 Runner 别名是 MthreadPool；这里每个 Runner 以 1 个线程创建，定时调度也使用一个单线程 MthreadPool。
- 双缓冲：描述两块 mmap 缓存的主从角色和交接，不意味着额外创建两组线程。

面试口述：业务线程完成日志正文参数格式化并入队；EffectiveSink 的后台工作线程取出消息后序列化，并在共享锁下执行压缩、加密、主映射区写入，容量不足时由同一线程同步扩容。达到交换条件后，工作线程交换主从缓存并向单线程 Runner 提交任务；Runner 将从缓存批量追加到日志文件。双缓存是数据交接机制，生产者—消费者是队列协作方式，线程池或工作线程组是执行载体。

## 源码依据

- log_variadic_handle.h：CreateAndSendLogMsg，正文格式化在入队前。
- sinks/effective_sink.h：PendingLogMsg、task_queue_、thread_count_{10}。
- sinks/effective_sink.cpp：Start、CreatAndAddThread、ThreadWork、WriteToCache、CacheToFile、Flush、PostSlaveTaskToWork。
- mmap.cpp：Init、Push、Reserve、Unmmap、MapFile。
- context/executor.cpp：ExecutorContext::AddRunner 创建 Runner(1)；ExecutorTime::Start 执行调度循环。
- context/executor.h：Runner=MthreadPool、time_thread{1}、PostRepeatDelayTask 的转投逻辑。
- context/thread_pool.cpp：CreateThread 在队列锁外执行 task()。
- context/context.h：POST_TASK、WAIT_TASK_IDLE、POST_REPEATED_TASK 宏。
