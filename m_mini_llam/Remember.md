# mini-llama 项目面试题

这份清单按面试出现概率和项目重要性排序。每题下面是可用于口述练习的模拟回答，依据当前源码和已有测试记录整理。涉及个人贡献时，请按自己的实际参与情况调整措辞；文档不能代替个人经历证明。建议先遮住答案自行回答，再对照源码核实。前 20 题是复习主线。

## 一、项目概览与个人贡献（1～10）

1. **请用两分钟介绍这个项目。**
   - 模拟回答：这是一个用 C++/CUDA 实现的轻量 Transformer 推理项目，支持 GGUF 和自定义模型加载、CPU/CUDA 后端、命令行生成和交互聊天。我会重点介绍模型前向、GPU attention、量化权重和测试验证这几部分。项目用 tiny 模型做算子与 CPU/CUDA/Python 数值回归，用真实 Qwen2 GGUF 验证加载和生成。已有 4090D 单次真实模型记录，prefill 为 7.99 tokens/s、decode 为 54.68 tokens/s；真实模型生成成功和 tiny 数值对齐是两项不同证据，尚不能说真实模型也完成了全量 logits 对齐。
2. **你在项目中具体负责或修改了哪些部分？**
   - 模拟回答：我主要修改了 CUDA attention 并行 kernel、GGUF 文件边界检查、Qwen2 的 Q/K/V bias tensor 名称匹配，以及 CPU/GPU 测试脚本和 benchmark。每项修改都对应一个问题：attention 曾需要确认并行归约和边界，GGUF 需要防止截断文件越界，真实 chat 需要匹配 `layers.X.bq/bk/bv`，测试脚本则要记录源码 hash、模型 hash 和 sanitizer 结果。修改后通过 CPU CTest、GPU CTest、真实 GGUF generate 和 memcheck/racecheck/synccheck 验证。
3. **一次完整的 `generate` 请求经过哪些阶段？**
   - 模拟回答：程序解析参数，加载模型与 tokenizer，配置计算后端，把 prompt 编码成 token，然后执行 prefill 并填充 KV cache。当前 `ForwardBatch` 内部逐 token 调用前向，并不是一次批量 GEMM。最后一个 prompt token 的 logits 用于采样第一个生成 token，后续再逐步 decode、采样和解码文本，直到 EOS 或长度上限。当前采样器有贪心、temperature 和 top-k，不能把 top-p 说成已实现能力；trace 分别记录加载、分词、prefill、decode 和采样。
4. **prefill 和 decode 有什么区别？为什么要分别统计吞吐？**
   - 模拟回答：prefill 消化已知的 prompt，decode 依赖上一步采样结果逐 token 推进。一般推理引擎可以把 prefill 做成矩阵乘批量计算，但本项目 `ForwardBatch` 目前仍逐 token 前向，因此我会区分理论优化空间和当前实现。prefill 吞吐按实际输入 token 数除以该阶段耗时，decode 按实际前向步数计算；生成 8 个 token 时，第一枚可来自 prefill，所以日志可能只有 7 次 decode。首 token 延迟还包括分词、采样等，不能直接等同于 prefill 时间。
5. **这个项目为什么同时保留 CPU 路径和 CUDA 路径？**
   - 模拟回答：CPU 路径容易调试，也能作为 CUDA 的参考实现和没有 GPU 时的 fallback；CUDA 路径把线性层、attention 和 KV cache 放到显卡上并行执行。双后端还可以通过逐步 logits 对齐发现设备实现中的错误，而不是只看最终文本。
6. **tiny 模型和真实 Qwen2 GGUF 在测试中的职责分别是什么？**
   - 模拟回答：tiny 模型参数少、运行快，适合覆盖 head_dim 边界、量化误差和 CPU/CUDA/Python 对齐；真实 Qwen2 才能验证大词表、真实 GGUF tensor 命名、tokenizer、chat 模板和实际显存占用。两者分别回答“实现是否正确”和“真实模型链路是否可用”。
7. **你如何证明 GPU 真的参与了计算，而不是 CPU fallback？**
   - 模拟回答：我会先确认日志显示 `backend: cuda` 和正确的设备信息，再查看 CUDA linear/attention 调用计数、host/device 拷贝计数以及 `cpu attention fallback calls: 0`。最后用 memcheck、racecheck 和 synccheck 检查 kernel。只有这些证据同时成立，才能说明请求确实走了 GPU 主路径。
8. **本项目最有代表性的结果是什么？**
   - 模拟回答：最有代表性的是仙宫云 RTX 4090D、CUDA 12.6 上真实 Qwen2-0.5B-Instruct-Q8_0 GGUF 的生成记录：7 个输入 token 的 prefill 为 875.680 ms，约 7.99 tokens/s；7 次 decode 为 128.014 ms，约 54.68 tokens/s。对应本地 CPU 耗时为 24886.374 ms 和 14086.460 ms，按原始耗时相除，加速比分别约 28.42 倍和 110.04 倍。README 旧表中的 28.38x/9.01x 与这些耗时不一致，面试不能沿用。跨机器、线程配置不同且只有单次冷运行，这组比例仅是样本观察，不能代表稳定性能。
9. **项目目前最大的已知限制是什么？**
   - 模拟回答：当前正式 benchmark 还需要完成预热、多次重复、p95 和峰值显存统计；真实模型的完整 CPU/GPU 逐步 logits 对齐也需要补充。现有结果已经证明真实 GGUF 可以加载和生成，但不能据此承诺所有模型、所有显卡和所有上下文长度都达到同样性能。
10. **如果重新设计，你会优先改进什么？**
   - 模拟回答：我会优先补齐可重复 benchmark 和资源监控，让性能结论有均值、方差和 p95；然后加入批处理和并发请求的独立 KV cache。与此同时补充真实模型逐层对齐、显存峰值统计，以及加载失败时包含 tensor 名称和 shape 的错误信息。

## 二、Transformer 与推理流程（11～22）

11. **一个 Transformer block 在本项目中包含哪些主要计算？**
    - 模拟回答：我会从 `src/forward.cpp` 的 pre-norm block 讲起：输入先做 RMSNorm，再通过线性层得到 Q/K/V；真实 Qwen2 还带可选 Q/K/V bias。Q/K 应用 RoPE，K/V 写入 cache，Q 与历史 K/V 做因果 attention，结果经过输出投影后与输入做残差相加。随后再做 RMSNorm 和门控 MLP，即 `down(SiLU(gate(x)) * up(x))`，再加一次残差。所有层结束后还有最终归一化和词表输出投影，得到 logits。
12. **Q、K、V 的形状如何确定？`heads` 和 `kv_heads` 不同时意味着什么？**
    - 模拟回答：以单 token 为例，Q reshape 为 `[n_heads, head_dim]`，K/V 为 `[n_kv_heads, head_dim]`。本次 Qwen2 的 Q 是 `[14,64]`，K/V 是 `[2,64]`，每 7 个 query head 共享一个 KV head。代码用 `kv_head = head / (n_heads / n_kv_heads)` 映射，并要求 head 数可整除。GQA 减少 K/V 的投影输出与缓存容量，但仍保留 14 个 query head 各自的 attention 输出。
13. **为什么 attention 要除以 `sqrt(head_dim)`？**
    - 模拟回答：如果 Q、K 各维近似独立、零均值、方差为 1，那么 d 项乘积之和的方差约为 d。除以 `sqrt(d)` 后，点积分布的尺度比较稳定，避免 head_dim 越大 softmax 越容易集中到单个位置。它与减去最大值的作用不同：缩放调整分布尺度，减最大值主要避免指数计算溢出。
14. **softmax 如何避免指数溢出？**
    - 模拟回答：使用 `exp(x_i-m) / sum(exp(x_j-m))`，其中 m 是有效位置的最大值。平移不会改变 softmax，但让指数参数不大于 0。当前 CUDA kernel 先并行求 max，再求指数和；没有分配到有效元素的线程分别贡献负无穷和 0，并避免计算 `-Inf-(-Inf)`。本项目只读取 `0..pos` 来实现因果约束；如果未来支持任意 mask，还要处理整行被 mask 的情况。
15. **RoPE 的作用是什么？为什么要区分 Normal 和 NeoX 布局？**
    - 模拟回答：RoPE 根据 token 位置和维度频率，对 Q、K 的二维分量施加旋转；旋转后的点积会包含相对位置差的信息。Normal 布局通常配对相邻维度 `(2i,2i+1)`，NeoX 布局配对前后半区 `(i,i+d/2)`。两者参数与权重约定必须一致，还要使用模型给出的 rope_theta。布局错了可能不越界，却会让 attention 数值和文本明显偏离，所以需要分别测试。
16. **KV cache 保存什么，为什么能加速 decode？**
    - 模拟回答：KV cache 保存每层历史 token 的 key 和 value，K 通常已经应用位置旋转。自回归生成时，历史 token 的表示不会受到未来 token 影响，因此可以直接复用。新 token 只做自己的前向和 KV 写入，再读取历史 KV 计算 attention。它省去了历史 token 的重复投影和前向，但当前 token 仍要关注历史位置，所以单步 attention 的工作量仍随上下文增长。
17. **KV cache 的内存大小如何估算？**
    - 模拟回答：连续 KV cache 的基础容量是 `B * L * S * Hkv * D * 2 * bytes`，其中 B 是并发序列数，L 是层数，S 是分配的上下文长度，2 表示 K 和 V。本次 Qwen2 为 24 层、2 个 KV head、head_dim=64，F32 单序列每个位置约占 24576 字节，也就是 24 KiB；若分配 32768 个位置则约 768 MiB。权重量化成 Q8 并不代表 KV 也变成 Q8；还应区分缓存容量、已写入长度和包含权重/临时缓冲的总显存。
18. **prefill 阶段是否也使用 KV cache？**
    - 模拟回答：会。prefill 要为后续生成建立每层的历史 K/V。当前 `ForwardBatch` 逐 token 前向，每一步写入当前位置，并且只读取到该位置为止，天然满足因果约束。理论上可以将 prompt 的投影改成批量 GEMM，再用带因果 mask 的批量 attention；那是下一步优化，不能把现在的 batch 容器等同于已经实现了 token 维度并行。
19. **生成 token 的采样流程是什么？temperature=0 时发生什么？**
    - 模拟回答：当前 `src/sampler.cpp` 先校验 logits 和采样参数。temperature 小于 `1e-6` 时采用 argmax；温度大于该阈值时，对候选 logits 做温度缩放和稳定 softmax，再按概率累计抽样。top-k 限制候选集合，top-p 当前没有实现。固定非零 seed 可以复现随机数流，seed=0 使用随机设备初始化；贪心路径本身不依赖随机 seed。
20. **为什么同一个 seed 仍可能在 CPU/GPU 上产生不同结果？**
    - 模拟回答：seed 只固定随机数流，不固定输入概率。CPU/GPU 的浮点累加顺序、融合乘加以及量化解码误差可能让 logits 略有不同；随机数落在概率区间边界附近时就可能选中不同 token。贪心模式在两个候选非常接近时也可能发生 top-1 翻转，之后上下文不同，误差会继续扩散。我会先固定 token ID 输入和参数，再逐步比较 logits；合法并行归约产生舍入差异，并不等于一定有数据竞争。
21. **如何判断 logits 对齐是“足够好”而不是只比较最终文本？**
    - 模拟回答：我会让两端使用同一模型、同一 token 前缀和同一位置，逐步导出整个词表的 logits，记录最大绝对误差、MAE、RMSE、相对误差和 top-1 一致率。参考值接近零时，相对误差需要分母下限，并结合绝对误差判断。F32 跨后端对齐和量化对原始 F32 的质量评估要分开设阈值；如果 token 已经分叉，应强制使用相同前缀继续比较，不能把不同输入产生的差异归为算子误差。
22. **为什么最终文本一致不能证明每一步 logits 都一致？**
    - 模拟回答：贪心生成只看最大 logit 的位置。例如 `[10,1,0]` 和 `[3,2,1]` 都选第一个 token，但置信度和其他候选分布差异很大。解码文本还可能隐藏特殊 token 等差异。所以相同文本只能证明这个样本的最终输出一致，不能代替 token ID、逐步 logits 和必要的逐层激活对齐，也不能据此证明所有 prompt 都正确。

## 三、CUDA、并行化与显存（23～34）

23. **`AttentionScoresKernel` 如何并行化？**
    - 模拟回答：将 query head/位置/score 映射到线程或 block，分阶段完成点积、归约和写回，避免整个序列串行。
24. **attention 中哪些归约操作最难并行？**
    - 模拟回答：Q·K 点积、softmax 的 max/sum 归约；要处理共享内存、同步、边界和数值稳定性。
25. **为什么不能简单让一个线程完成整行 attention？**
    - 模拟回答：并行度低，长序列下延迟高；还无法充分利用 GPU 的 memory bandwidth 和算力。
26. **CUDA kernel 中什么时候需要 `__syncthreads()`？**
    - 模拟回答：block 内线程共享数据且后续线程会读取时；不能用它同步不同 block，也不能放在分支导致部分线程跳过的位置。
27. **如何避免 attention kernel 的越界访问？**
    - 模拟回答：对 head_dim、序列位置和 padding 做边界判断，使用统一的有效长度，并针对边界尺寸测试。
28. **为什么 `head_dim=7/128/129` 这类边界值值得测试？**
    - 模拟回答：检查非 warp 对齐、恰好 warp 对齐和跨 warp 尺寸下的索引、归约和共享内存逻辑。
29. **global memory、shared memory、register 各有什么取舍？**
    - 模拟回答：global 容量大但延迟高；shared 可协作缓存但受 block 容量限制；register 快但过多会降低 occupancy。
30. **什么是 coalesced memory access？本项目哪些数据访问应关注它？**
    - 模拟回答：相邻线程访问相邻地址；关注权重、KV cache 和 activation 的布局，避免跨 stride 访问造成带宽浪费。
31. **如何解释 GPU 加速比没有达到理论峰值？**
    - 模拟回答：模型较小、kernel launch、CPU sampler、同步和 PCIe/显存带宽、量化解码及低 occupancy 都会限制性能。
32. **本项目为什么要统计 host-to-device 和 device-to-host copies？**
    - 模拟回答：拷贝会造成额外延迟；计数和字节数可以判断是否实现了 device-resident decode，以及是否存在隐性回传。
33. **如何定位 CUDA kernel 的非法内存访问？**
    - 模拟回答：先缩小到最小测试，再用 compute-sanitizer memcheck，结合 kernel 参数、边界值和 device assert 定位。
34. **racecheck 和 synccheck 分别解决什么问题？**
    - 模拟回答：racecheck 查共享/全局数据竞争；synccheck 查 barrier 使用和线程发散导致的同步错误；二者不能互相替代。

## 四、GGUF、量化与 Tokenizer（35～42）

35. **GGUF 文件通常包含哪些区域？**
    - 模拟回答：header、metadata、tensor descriptors 和 tensor data；需要按 alignment 和 data offset 正确定位。
36. **GGUF 加载时如何防止“文件截断却继续读”的问题？**
    - 模拟回答：对 header、metadata、tensor descriptors、data offset 和每个 tensor 的范围做整数溢出与文件长度检查。
37. **Q8_0 和 Q4_0 的基本思想是什么？**
    - 模拟回答：按 block 存储 scale 与低 bit 权重，通过反量化近似原始 F32；Q4 进一步降低存储，但误差更大。
38. **量化为什么通常能提高速度和降低内存？**
    - 模拟回答：权重更小，减少内存带宽和 cache 压力；代价是反量化开销、实现复杂度和数值误差。
39. **为什么量化模型需要单独的 logits 误差阈值？**
    - 模拟回答：量化误差是算法预期的一部分，不能使用 F32 路径的极严阈值；应同时观察 top-1 和生成稳定性。
40. **Q4_1 与 Q4_0 有什么区别？为什么 CLI 不应假装支持未实现格式？**
    - 模拟回答：block 参数和编码方式不同；未实现格式若被接受会导致错误结果，CLI 应明确拒绝并列出支持列表。
41. **真实 Qwen2 chat 报 `CudaAddBiasWeight: weight is not load` 的可能原因是什么？**
    - 模拟回答：GGUF tensor 命名与代码查找名称不一致；需要核对 Q/K/V bias 的实际名称、层号和缺失权重处理。
42. **Tokenizer 为什么会影响性能和正确性？**
    - 模拟回答：token 数量决定 prefill/decode 工作量；BPE merges、special token、BOS/EOS 和 chat template 不一致会改变输入输出。

## 五、测试、排障与结果可信度（43～50）

43. **为什么要同时有 CTest、Python reference 和真实 GGUF smoke test？**
    - 模拟回答：CTest 覆盖组件与边界，Python 验证数值，真实 GGUF 验证格式和端到端链路，三者发现的问题不同。
44. **CPU/GPU 测试报告至少应记录哪些信息？**
    - 模拟回答：commit/source hash、硬件、CUDA/编译器版本、模型和 tokenizer hash、命令、退出码、耗时、吞吐、显存、错误与 sanitizer 结果。
45. **为什么 sanitizer 运行时间不能用于性能比较？**
    - 模拟回答：sanitizer 会插入检查并显著改变 kernel 行为、同步和内存访问，结果不代表正常运行。
46. **测试命令长时间没有输出时，你如何判断是卡死还是正常运行？**
    - 模拟回答：查看进程树、CPU/GPU 利用率、线程状态、日志文件更新时间和超时；区分等待 stdin、编译、模型加载和 kernel 死锁。
47. **为什么 CPU chat 测试容易阻塞自动化脚本？**
    - 模拟回答：交互程序等待 stdin；自动化应使用 EOF/重定向输入或专用非交互测试，并设置明确超时。
48. **如何设计一个可重复的 CPU/GPU benchmark？**
    - 模拟回答：固定模型、prompt、seed、线程和量化；预热后多次重复，分别报告均值、方差/p95，并记录环境和峰值资源。
49. **当前 README 中的 28.38x 和 9.01x 为什么只能称为方向性结果？**
    - 模拟回答：仅单次冷运行，CPU/GPU 硬件环境和线程数不同，尚未完成正式重复 benchmark。
50. **如果测试通过但用户 chat 仍崩溃，你会如何继续定位？**
    - 模拟回答：收集最小复现、完整 stderr、模型 tensor 列表和 hash；先复现加载/单层/单 token，再检查 bias、shape、dtype、设备指针和 sanitizer。

## 六、性能与工程设计（51～60）

51. **prefill 和 decode 的优化重点分别是什么？**
    - 模拟回答：prefill 偏向矩阵乘吞吐和批量并行；decode 偏向 KV cache 访问、kernel launch、同步和低 batch 延迟。
52. **如何进一步提高 decode tokens/s？**
    - 模拟回答：减少 host/device 往返，融合小 kernel，优化 KV cache 布局，使用 persistent/batched decode，并让采样也尽量设备化。
53. **为什么一个 0.5B 模型在 4090D 上仍可能没有很高利用率？**
    - 模拟回答：工作量太小，kernel launch 和内存延迟占比高；GPU 规模远大于单 token decode 的并行需求。
54. **CPU 多线程一定比单线程快吗？**
    - 模拟回答：不一定；需考虑矩阵规模、线程同步、NUMA、缓存和调度开销，必须用实测数据验证。
55. **如何设计批量推理或并发 chat 服务？**
    - 模拟回答：请求队列、动态 batching、独立 KV cache、生命周期管理、限流、超时和结果回收；避免不同请求共享可变状态。
56. **如何处理多个请求的显存和 KV cache 隔离？**
    - 模拟回答：预分配/分段池、请求级 offset 和容量检查；请求结束及时回收，防止越界和跨请求数据泄漏。
57. **模型加载为什么应支持错误回滚和清晰错误信息？**
    - 模拟回答：GGUF 或权重不完整时，部分 GPU 分配不能泄漏；错误应指出 tensor 名、shape、dtype 和期望/实际值。
58. **如何保证 CPU 和 CUDA 两个后端长期不漂移？**
    - 模拟回答：共享算子契约、参考实现、逐层对齐测试、固定 golden case、CI 编译矩阵和定期真实模型 smoke test。
59. **如果要加入多 GPU 支持，最先遇到哪些问题？**
    - 模拟回答：权重切分、KV cache 放置、跨设备通信、stream/event 同步、设备选择和错误恢复；小模型还可能因通信开销变慢。
60. **如果让你把这个项目交付成生产服务，还缺什么？**
    - 模拟回答：API 层、并发与队列、鉴权、监控、结构化日志、模型热加载/版本管理、资源配额、压测、回归 CI 和安全审计。

## 面试前准备清单

- 能不看文档解释一次 generate 的完整数据流，并指出对应源码文件。
- 能说明 `AttentionScoresKernel` 的并行映射、同步点和边界测试。
- 能背出本次真实 Qwen2/4090D 的测试边界：prefill 7.99 tokens/s、decode 54.68 tokens/s，以及为何不能直接当作正式 benchmark。
- 能解释 GGUF 截断检查、Q/K/V bias 命名问题和 tokenizer 对齐问题。
- 能现场给出一条 CPU 测试、一条 GPU 测试和一条 sanitizer 排障命令，并说明报告应记录什么。
