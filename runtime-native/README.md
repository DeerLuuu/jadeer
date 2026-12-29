# runtime-native

Jadeer 语言的 runtime-native C 库（`jadeer_rt`）：保守式 stop-the-world mark-and-sweep GC 之上的数据值类型、容器、对象/可调用值层、最小字节码 VM、运行时异常层（try/except/finally）、协作式 JTask 调度与可挂起协程（await/yield）、原生 OS/平台 port 层（UTF-8 文件/目录、stdout/stderr、argv/env、时钟）、JBigInt 完整整数运算层（floor 除法/取模、乘方、位运算/移位、i64 转换，RN-H）、语言级 VM opcode 层（容器/对象/类/方法分派/全局/调用约定/类型检查，RN-I-A）、.jbc 字节码文件格式（序列化/加载/校验，RN-I-B），以及前端无关原生工具链（`jadeer-vm` 运行器与 `jadeer-jbc` 检查工具，A1/A2）与宿主 builtin 层（Host Builtins / Native Call ABI：.jbc 中的代码经每 JState 注册表按名调用注入的宿主能力，RN-J）。C11，无第三方依赖。

## 当前范围（Stage RN-A + RN-B + RN-C + VM-0 + RN-D + RN-E + RN-F + RN-G + RN-H + RN-I-A + RN-I-B + 工具链 A1/A2 + Host Builtins RN-J 已交付）

已实现并冻结（契约见 `../docs/RUNTIME_NATIVE_VALUE_TYPES_CONTRACT.md`、`../docs/RUNTIME_NATIVE_COLLECTION_TYPES_CONTRACT.md`、`../docs/RUNTIME_NATIVE_OBJECT_TYPES_CONTRACT.md`、`../docs/RUNTIME_NATIVE_VM_CORE_CONTRACT.md`、`../docs/RUNTIME_NATIVE_EXCEPTIONS_CONTRACT.md`、`../docs/RUNTIME_NATIVE_TASKS_CONTRACT.md`、`../docs/RUNTIME_NATIVE_SUSPEND_CONTRACT.md`、`../docs/RUNTIME_NATIVE_PLATFORM_CONTRACT.md`、`../docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md`、`../docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md`、`../docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md`、`../docs/JADEER_VM_RUNNER_CONTRACT.md`（A1 运行器）、`../docs/JADEER_JBC_TOOL_CONTRACT.md`（A2 检查工具）与 `../docs/JADEER_HOST_BUILTINS_CONTRACT.md`（RN-J 宿主 builtin 层））：

> **VM v3 call-centric（t3 core-dev 已实现；后记见文末）：** `.jbc` v3（只接受 v3）、`JO_CALL_METHOD=0x4F`/`JO_CALL_SUPER=0x50`、类方法哈希索引 + 名字 intern、原地帧（去参数 malloc）、fast/slow 帧、String 哈希缓存 / Array pop 清槽、GC/VM profiling；Dict/Set u32 索引与 Array 内联等内部表
>
> **最终状态（t8 集成，2026-12-26）：** t7 `needs_revision` → t9 修复 → t10 复审 **verdict=pass**；最终固定点 `1,372,098 B / 0E0D659E…C0880`（stage1=stage2=stage3）。最终报告 `../docs/JADEER_VM_V3_INTEGRATION_REPORT_2026-12-26.md`；审核 `VM_V3_FINAL_REVIEW_2026-12-26.md`（t7）、`VM_V3_FINAL_REVIEW_ROUND2_2026-12-26.md`（t10）；修复 `../docs/JADEER_VM_V3_T9_REPAIR_REPORT_2026-12-26.md`。示重做、GC 调参由后续任务接续；`J_HOST_ABI_VERSION` 保持 1。契约：[`../docs/JADEER_VM_V3_CALL_CENTRIC_CONTRACT_2026-12-26.md`](../docs/JADEER_VM_V3_CALL_CENTRIC_CONTRACT_2026-12-26.md)。

- **JValue**：null/bool/float 构造、tag 查询、带错误码的安全访问（`JResult`）。
- **JBigInt**：任意精度整数（小端 uint32 limbs）：构造、十进制解析/输出、比较、加/减/乘（RN-A）与完整数值运算（RN-H，见下）。
- **JString**：UTF-8（RFC 3629 严格校验）：构造/字节长度/码点数/只读访问/字节相等与比较/拼接。
- **JArray**：push/pop/get/set/len/clear/contains/clone，引用语义，GC 管理。
- **JTuple**：不可变定长序列。
- **JDict**：插入有序哈希字典（put/get/remove/contains/keys/values/len/clear，0.75 负载扩容）。
- **JSet**：插入有序集合（add/remove/contains/len/clear/items）。
- **JClass**（RN-C）：类元数据（名称/单继承 base/prefix 字段布局/字段名解析 `j_class_field_index`、`j_class_is_kind`；字段名沿 base 链唯一，base 环为编程错误）。
- **JObject**（RN-C）：实例（class + 字段槽，默认全 `JV_NULL`；`j_object_get/set` 按全局下标访问，越界 abort）。
- **JFunction**（RN-C）：原生函数描述（`JNativeFn(s, args, argc, out)` 回调、arity/variadic、`j_function_call`）。
- **JCallable**（RN-C）：函数引用对象（未绑定引用 / 绑定 receiver 的绑定方法；`j_callable_bind/call` 动态调用，arity 不符 → `JR_ERR_ARITY`；身份相等、不可哈希）。`j_callable_from_function` 错误 tag 路径返回 `JV_NULL`（带内错误、零副作用）。
- **字节码函数/模块（VM-0）**：`JBytecodeFunction`（常量池任意 JValue、32 位指令单元数组、可选调试行表；`j_vm_function_new/set_const/set_line_table/validate` + 访问器）与 `JModule`（命名函数注册表：`j_vm_module_new/add_function/find_function/function_count/function_at`；句柄为 JV_OBJECT tag + OBJ_MODULE kind）。追加式扩展：`JV_BYTECODE_FN=14`、`OBJ_BYTECODE_FN=12/OBJ_MODULE=13`、`JR_ERR_VM_STACK_OVERFLOW=7/JR_ERR_STEP_LIMIT=8/JR_ERR_BAD_ENCODING=9`。
- **指令集（VM-0）**：20 个冻结 opcode（0x00–0x14，编码 `op:8 | operand:24`）：LOAD_NULL/TRUE/FALSE/CONST、POP/DUP、LOAD/STORE_LOCAL、JUMP/JUMP_IF_FALSE/JUMP_IF_TRUE（循环=回向跳转）、ADD/SUB/MUL（BIGINT 对与 FLOAT 对，无隐式转换）、EQ/CMP_LT/CMP_GT/NOT、CALL（统一分派字节码函数/JFunction/JCallable）、RET（空栈→null；隐式结束→null）。
- **VM 状态与运行（VM-0）**：`JVm` 内嵌 `JState`；`j_vm_run` 入口（六步预检、嵌套禁止）；操作数栈/调用帧单缓冲分区（[fn 槽][局部槽][操作数区]）；`JVmErrorInfo`（fn/ip/line）诊断；运行时错误整次 unwind、`*out` 不写（无部分展开/无 catch）；`j_vm_set_limits`（默认 max_steps=10,000,000 / max_depth=256 / max_stack_slots=1<<20；0=恢复默认、UINT64_MAX/SIZE_MAX=不限）；`j_vm_validate` 结构校验 V1–V5（模块注册期 / run 入口 / 首次派发三处触发）。
- **JThrowable 异常对象（RN-D）**：不可变异常值（内部 kind `OBJ_THROWABLE=14`、JV_OBJECT 句柄）：class（JClass，`j_throwable_matches` 按 is_kind 匹配、JV_NULL 通配）/message（可缺省）/cause（JV_NULL 或 throwable，链结构性无环）；`j_value_is_throwable` 判定；身份相等、不可哈希（JV_OBJECT 既有语义）。
- **VM 异常机制（RN-D）**：`JO_THROW=0x15`/`JO_END_FINALLY=0x16`；函数级异常表 `JVmExEntry`（窗口 [start,end) + handler + cls_const 走常量池，JV_NULL 通配；`j_vm_function_set_ex_table` 一次性设置；校验规则 V6/V7）；表序权威匹配/多分支；rethrow=同句柄重抛；跨帧 unwind（覆盖 ip=最近执行单元）；finally 五类控制流语义（throw/return 挂起/正常路由/隐式结束不触发/RET-in-finally 覆盖吞异常）；未捕获 → `JR_ERR_UNCAUGHT=11` + `*out`=throwable + last_error origin；原生回调桥 `JR_ERR_THROWN=10`（`*out` 必读唯一例外）。分界：VM 内部错误（类型/arity/栈/步数/校验）绝不查异常表、整次 unwind——语言异常唯一入口 JO_THROW/桥、唯一出口 JR_ERR_UNCAUGHT。
- **JTask 与协作调度（RN-E）**：认领预留 `JV_TASK=12`/`OBJ_TASK=10`；`JTask`（fn/args/state/result/exception/error，x64 sizeof==96 → RN-F 起追加快照/等待/交付字段为 176）；状态机 `JTaskState`（PENDING/READY/RUNNING/COMPLETED/FAILED/CANCELLED，RN-F 追加 WAITING=6；任务至多完成一次）；`j_task_drive` 出队头任务执行一个切片（RN-E 为完整 run-to-completion；RN-F 起切片化，见下条；空队 → JV_NULL；运行任务由 drive root 保护）；`j_task_await`（PENDING 自动 start、按切片推进至目标终态、终态读取幂等；交付 = 返回错误码 + `*out` 约定，UNCAUGHT 时 `*out`=throwable；RN-F 起 FIFO 清空而目标未终态 → `JR_ERR_DEADLOCK`）；`j_task_new/start/cancel/state/result/exception`（构造校验 arity→validate 零副作用；cancel PENDING/READY 保序出队，RN-F 起含 WAITING）；`JR_ERR_CANCELLED=12/JR_ERR_BAD_STATE=13`。每 JState 恰一个就绪 FIFO（确定性顺序）；活动 VM run 内 new/start/cancel/读允许、drive/await abort。任务内异常交互：捕获不影响结局、未捕获 → FAILED（finally 先于 FAILED 标记）、VM 内部错误 → FAILED 不查表。
- **可挂起任务（RN-F）**：`JO_AWAIT=0x17`（operand 恒 0、目标弹自值栈；7 步检查序：下溢/无任务上下文 BAD_STATE/坏句柄 BAD_TAG/自等待·等待链环 DEADLOCK/PENDING auto-start/终态即时交付或挂起。终态四映射：COMPLETED push result；FAILED-UNCAUGHT 在 await 单元重注入 throwable 走异常表（except/finally/supersede 全语义）；FAILED 内部码与 CANCELLED 走内部错误通道整片 unwind 不查表）与 `JO_YIELD=0x18`（void 让出、操作数区逐槽保真、重入就绪 FIFO 尾保持 READY⟺在队）；`JT_WAITING=6`（await 挂起：不在队、持快照、登记于目标 waiter 列表）与 `JR_ERR_DEADLOCK=14`；逐任务独立快照 `JTaskSnapshot`（帧/局部/操作数/pending_ex/pending_ret/派发游标，指针转移零拷贝；x64 sizeof(JTaskSnapshot)==112、sizeof(JTask)==176、sizeof(JVm)==200 含 owner@192；**这些是 RN-F 时点数值**，其后 Exceptions v1 与 async v1 再追加字段，当前为 `sizeof(JTaskSnapshot)==152`、`sizeof(JTask)==200`、`sizeof(JVm)==240`，见下方 async 节与 async 契约）；每 `j_task_drive` 一个切片、每片满步数预算、limits live 生效；唤醒协议按登记序 FIFO 入队尾、outcome 唤醒时一次性复制交付（0 步，交付后与目标解耦）；校验 V1=0x00..0x18、V2 扩充（0x19..0xFF 保留）；直接 `j_vm_run` 遇 0x17/0x18 → `JR_ERR_BAD_STATE`；await/yield 可位于 try/except/finally 内（异常/返回挂起态跨挂起逐位保真）。
- **原生平台层（RN-G）**：OS port 层（`src/platform.{h,c}`，Windows/POSIX 条件编译，MSVC x64 为验证平台；OS 头仅出现在 platform.c）：UTF-8 路径文件 API——`j_fs_read_string`（整文件读为严格校验 JString，超 16 MiB → `JR_ERR_RANGE`）、`j_fs_read_bytes`（公开原始字节读：任意内容含 NUL/非 UTF-8 → 等长 `Array[int]`，每字节一个 0..255 BigInt；不做 UTF-8 校验，超 16 MiB → `JR_ERR_RANGE`，缺失/目录/坏路径键错误映射同 `j_fs_read_string`）、`j_fs_write_file`（创建/截断写、返回前关闭）、`j_fs_exists`/`j_fs_is_dir`（stat 语义，缺失 → `JR_OK`+false）、`j_fs_list_dir`（条目名 Array[String]，`.`/`..` 滤除，两阶段零副作用）；stdout/stderr 原始字节写/刷新（`j_io_write_*`/`j_io_flush_*`）与每 JState 可注入 sink（`j_io_set_*_sink`，`fn==NULL` 恢复默认；注入态 flush 为空操作）；argv 注册式（`j_process_set_args` 每进程恰一次、深拷贝、非法 UTF-8 零副作用且不消耗注册机会）与环境变量读取（`j_process_env`：缺失 → `JV_NULL`、空值 → len 0 JString、孤代理 → `JR_ERR_INVALID_UTF8`）；时钟（`j_time_monotonic_ms` 单调非降、`j_time_unix_ms` 墙钟毫秒，均无 JState、不失败）；错误模型追加 `JR_ERR_NOT_FOUND=15/JR_ERR_IO=16/JR_ERR_BAD_ARG=17`（粗类映射，不暴露 errno/GetLastError），全部可恢复失败零副作用；limits：路径/env 名 ≤ 4096 UTF-8 字节（`J_PLATFORM_MAX_TEXT_BYTES`）、整文件读 ≤ 16 MiB（`J_FS_MAX_FILE_BYTES`）；OOM 仍走 `j_rt_oom`（报告不经 sink、注入 sink 不可捕获）。
- **GC**：所有对象/容器子对象追踪、析构释放缓冲、root 栈（`j_root_mark/push/restore`）、stress collection、OOM → abort；RN-C 扩展：OBJ_CLASS/OBJECT/FUNCTION/CALLABLE 标记与析构，对象图循环引用可回收。
- **BigInt 数值运算层（RN-H）**：`src/bigint.c` 原地扩展（无新 src 文件）：floor 除法 `j_bigint_div`、取模 `j_bigint_mod`、商余同取 `j_bigint_divmod`（不变式 a == b·q + r、余数符号随除数、|q| ≤ |a|，INT64_MIN//−1 == 2^63）；乘方 `j_bigint_pow`（指数为 BigInt 且须 ≥0、`0**0 == 1`、平方-乘、符号按指数奇偶）；位运算 `j_bigint_and/or/xor/inv`（无穷二进制补码语义、`inv(x) == −x−1`、负号规则与 De Morgan 恒等式）；移位 `j_bigint_shl/shr`（`>>` 为 floor 算术右移，大移位收敛 0/−1，计数为 BigInt 且须 ≥0）；i64 转换 `j_bigint_fits_i64`/`j_bigint_to_i64`（[INT64_MIN, INT64_MAX] 判定与无 UB 精确转换、from_i64 往返）。错误模型追加 `JR_ERR_DIV_ZERO=18`（除零）与 `JR_ERR_BAD_VALUE=19`（负指数/负移位），i64 越界与幅度超限复用 `JR_ERR_RANGE=4`；全部可恢复失败零副作用（零对象、out 不写、操作数不变）。资源上限 `J_BIGINT_MAX_LIMBS = 2^24` limbs（64 MiB 幅度缓冲，≈1.6×10^8 位十进制）——pow/shl 按冻结判定序预检（pow 七步/shl 四步），超限拒绝；本层无指令步数预算。语义以 CPython int 为对照基准（dev-only 差分 harness 多轮多种子 0 不匹配）；全部结果经 bigint_make 规范化（恒返新对象、操作数不可变、别名安全）。
- **语言级 VM opcode 层（RN-I-A）**：46 个新 opcode（0x19–0x46，append-only；0x47..0xFF 保留）——容器 24（Array/Tuple/Dict/Set 的 NEW_*/PUT/GET/TRY_GET/REMOVE/CONTAINS/KEYS/VALUES/ITEMS/PUSH/POP/GET/SET/NEW_TUPLE/TUPLE_GET/LEN/SEQ_CONTAINS、STR_CONCAT、VALUE_EQ 深度值相等，统一"消费式"栈纪律）；数值 10（DIV/FLOORDIV/MOD/POW/位运算/移位，通道化 RN-H，`/` 恒产 FLOAT、混合 BIGINT→FLOAT 单向提升经 `j_bigint_to_double`）；对象/类 7（NEW_OBJECT/GET/SET_FIELD/IS_KIND（类∨接口闭包，JV_NULL 通配）/HAS_TRAIT/GET/SET_STATIC）；方法/全局/调用 5（LOAD_METHOD/LOAD_SUPER/GET/SET_GLOBAL/CALL_TUPLE）。元数据：JClass 追加方法表/静态槽/trait 名/接口表/abstract/interface 标记（一次性 setter：`j_class_set_method_table/static_table/trait_names/interfaces/abstract/interface` + `find_method/static_index/implements` 等查询）；`OBJ_METHOD=15` 绑定方法对象（LOAD_METHOD 产出、JO_CALL 注入 receiver 槽 0）；`JBytecodeFunction` 追加 home/variadic/super_target（一次性 setter）；`JModule` 追加全局槽（`j_vm_module_add_global` + GET/SET_GLOBAL 经 home 寻址，值初值 JV_NULL——init 为前端 init 函数职责）；变参 = 尾槽打包 JTuple（`j_vm_function_set_variadic`）；调用约定（关键字/默认参数重排、kwargs 解糖、out 参数盒装 copy-out）全在前端脱糖，VM 零专用 opcode。校验 V1=0x00..0x46/V2/V3 扩充 + V9（槽位不静态检查）；`JO_VALUE_EQ` 深度上限 `J_VALUE_EQ_MAX_DEPTH=256`。错误码零新增（复用 RANGE/BAD_TAG/UNHASHABLE/NOT_FOUND/DIV_ZERO/BAD_VALUE/ARITY/BAD_STATE/BAD_ENCODING 等）。类常量/枚举 = 常量池/builder 单例策略（零枚举运行时机制）。
- **.jbc 字节码文件格式（RN-I-B）**：`src/bc_format.c` 五 API——`j_bc_save`（模块闭包 → malloc 镜像，确定性：固定后序 DFS + 指针身份去重，零 GC 分配零 collection）、`j_bc_free`、`j_bc_load`（两阶段原子：阶段 1 纯解析全核验零 GC 分配零副作用，阶段 2 拓扑构建全成根 stress 安全；加载即通过等价 validate）、`j_bc_save_file`/`j_bc_load_file`（内部复用 RN-G port 层，路径键规则与错误映射沿 RN-G）。镜像 = 32 字节头（magic `"JADEERBC"`/version=1/flags bit0/pool_count/root_index）+ 值池记录（`tag|body_len|body`，11 值 tag + 类/throwable/模块/实例/函数五记录）+ 可选 FNV-1a 64 末尾校验和（save 恒带、load 双形态）；全小端无对齐。序列化面 = 代码+元数据+常量值：全局/静态只带名字表（值加载恒 JV_NULL——.jbc 是代码非状态转储）；原生 fn/callable/bound-method/task/JV_INT/外部模块函数引用 → `JR_ERR_UNSERIALIZABLE=21`；版本/魔数/未知 flag 位 → `JR_ERR_BAD_VERSION=20`；加载结构违规 → `JR_ERR_BAD_ENCODING`（L0..L12 规则：截断/垃圾/越界/类型错位/重复名/不可变环拒·可变环合法/等价 V1..V9）。强承诺：`save(load(save(M)))==save(M)` 逐字节 + 加载产物执行等价 + 身份拓扑保持（enum 单例等共享对象加载后仍共享）；上限：镜像 64 MiB（`J_BC_MAX_IMAGE_BYTES`）/池 2^24/串 16 MiB/ex 2^20；v1 = 单模块镜像、严格拒绝未知（无前向兼容跳过）、版本递增演进；加载器图遍历为栈安全迭代实现（合法深链可加载，深链测试 120000 层）。
- **原生工具链（A1/A2）**：`tools/vm_runner.c`（`jadeer-vm` 运行器：加载 .jbc、默认 `main`/`--entry` 首个同名匹配、arity==0、`--` 后参数经 `j_process_set_args` 注册、`--max-steps/--max-depth/--max-stack-slots` limits、返回值丢弃、未捕获 throwable 可读显示、退出码 0–5）与 `tools/jbc_tool.c`（`jadeer-jbc` info/validate/dump：`j_bc_load` 权威验证门禁 + 自带 v1 只读解析、确定性文本输出、float 位模式 hex、不执行字节码）；主仓 ctest 第 15/16 目标 `test_vm_runner`/`test_jbc_tool`，独立套件 `tests/vm-runner-independent/` 与 `tests/jbc-tool-independent/`（各 5 套件）。契约见 `../docs/JADEER_VM_RUNNER_CONTRACT.md` 与 `../docs/JADEER_JBC_TOOL_CONTRACT.md`（含实现期 errata 与最终集成验证记录 §17）；用法/退出码/限制见下文"工具（A1/A2）"节。
- **宿主 builtin 层（RN-J）**：`src/host_builtins.{h,c}`——每 JState builtin 注册表（显式一次性注入 `j_host_builtins_set(J_HOST_SET_NONE/CORE)`；未配置 = 零能力安全默认；`J_HOST_ABI_VERSION=1`）；核心表 26 builtin（`J_HOST_BUILTIN_COUNT=26`；id 1..14 为 RN-J 冻结行、逐字段/语义原样保留，id 15/16 追加）：`fs.read_text/write_text/list_dir/exists/is_dir`、`stdout.write/flush`、`stderr.write/flush`、`proc.args/env`、`time.monotonic_ms/unix_ms`（u64 高/低位精确转 BigInt）、`bc.save_file`（保存调用方所在模块）、`fs.write_bytes(path: String, data: Array[int]) -> Null`（id 15，arity 2，非 variadic，FS：`Array[int]` 原始字节 0..255 写文件，先整体逐项校验再写——非 int 元素 → `HostBadArg`、越界/超 int64 → `HostRange`，校验失败不触碰旧文件）、`fs.read_bytes(path: String) -> Array[int]`（id 16，arity 1，非 variadic，FS：任意原始字节含 0x00/0x80..0xFF/非法 UTF-8 → 长度/内容一致的 `Array[int]`，16 MiB 读取上限）；`fs.read_bytes` 复用公开原始字节读 `j_fs_read_bytes`（声明于 `include/jadeer_rt.h`，`platform.c` 实现）；`fs.write_bytes` 复用既有 `j_fs_write_file`；再追加的纯字符串/格式化 builtin（id 17..22，固定 arity、非 variadic，新描述性能力位 `J_HOST_CAP_STR=1u<<5`，无隐式 I/O）：`str.len(text: String) -> int`（id 17，Unicode 标量数而非 UTF-8 字节数）、`str.at(text: String, index: int) -> String`（id 18，0-based 标量索引返回新单标量串；负数/越界/超 int64 → `HostRange`，消息 `str.at: range`）、`str.starts_with(text: String, prefix: String) -> bool`（id 19）、`str.ends_with(text: String, suffix: String) -> bool`（id 20）、`str.from_int(value: int) -> String`（id 21，任意精度 BigInt 的规范十进制，含 0/负数/多 limb 大整数）、`str.from_bool(value: bool) -> String`（id 22，`true`/`false`）；再追加的纯字节/位视图 builtin（id 23..24，固定 arity 1、非 variadic，无隐式 I/O）：`str.utf8_bytes(text: String) -> Array[int]`（id 23，`J_HOST_CAP_STR`，把字符串的 UTF-8 字节按序展开为 0..255 的 `Array[int]`：无 BOM、空串→空数组、嵌入 NUL 保留、CJK/emoji/4 字节标量逐字节精确，数组长度 == JString 字节数）、`num.float_bits(value: float) -> Array[int]`（id 24，新描述性能力位 `J_HOST_CAP_NUM=1u<<6`，IEEE-754 binary64 的 8 字节**小端**位模式，逐位保留 ±0/NaN 载荷/±Inf/次正规数）；再追加的纯字节序列 builtin（id 25..26，固定 arity 1、非 variadic，新描述性能力位 `J_HOST_CAP_BYTES=1u<<7`，无隐式 I/O）：`bytes.concat(parts: Array[Array[int]]) -> Array[int]`（id 25，按 parts 顺序展平，空 parts→空数组，空内层数组直接跳过，元素限 0..255；内层非 Array/非 int 元素→`HostBadArg`，越界/超 int64→`HostRange`，消息分别为 `bytes.concat: bad-arg`/`bytes.concat: range`；先整体校验再创建新结果数组）、`bytes.fnv1a64(data: Array[int]) -> int`（id 26，标准 FNV-1a 64-bit：offset basis 14695981039346656037、prime 1099511628211、按无符号 64-bit 掩码，结果非负 BigInt，与旧 `fnv1a64` 逐位一致；非 int 元素→`HostBadArg`、越界/超 int64→`HostRange`，消息 `bytes.fnv1a64: bad-arg`/`bytes.fnv1a64: range`）；此时计数为 26 builtins / 34 槽（`slots[0..25]` 绑定句柄、`slots[26..33]` Host 类）；标签/arity 违规仍走 VM 内部通道；.jbc **v2**（接受 {1,2}）新值池记录 `HOST_BUILTIN(0x0C)`/`HOST_CLASS(0x0D)` 按名加载时绑定（缺失 → `JR_ERR_MISSING_BUILTIN=22`，零副作用；永不序列化指针；无 HOST 引用闭包仍存 v1 逐字节不变，最小版本发射）；绑定句柄为普通 `JV_FUNCTION`（arity/tag 违规走 VM 内部通道整次 unwind，运行期失败经 `JR_ERR_THROWN` 桥抛**冻结 Host 异常八类**——`HostError` 基类 + NotFound/IO/BadArg/Range/InvalidUtf8/BadState/Unserializable，消息 `"<name>: <code-name>"`，可被 except/finally 捕获）；`j_host_builtin` 供 builder 通道取绑定句柄（未知名 → `JV_NULL`）；无新 opcode/JTag；caps 位仅描述性、无权限强制。契约见 `../docs/JADEER_HOST_BUILTINS_CONTRACT.md`（含 §16 集成记录、Errata-RJ1..RJ5、§17 原始字节 FS 扩展、§18 String/格式化扩展、§19 UTF-8 字节/float 位模式扩展与 §20 字节序列扩展）。
- **GC（VM-0 扩展）**：VM 栈/局部/临时值经 buffer-root（`j_root_buffer/set/drop`，二级间接跟随 realloc）整体成根；常量池随函数对象 mark、模块函数随模块 mark；`JV_BYTECODE_FN` 纳入 GC 指针与身份相等（不可哈希）；自引用函数环可回收；stress 全程安全；`j_rt_free` 释放 VM 缓冲（运行中 abort）。
- **GC（RN-D/RN-E 扩展）**：OBJ_THROWABLE mark cls/message/cause（析构无额外缓冲）；OBJ_TASK mark fn/args/result/exception（析构 free(args)）；VM 在途异常/挂起返回经 pending_ex/pending_ret 两平行缓冲 buffer-root 成根；JTask 就绪 FIFO 经惰性 buffer-root 成根、drive 期间的运行任务由 root 栈保护；`j_rt_free` 追加释放 pending/FIFO 缓冲。
- **GC（RN-F 扩展）**：OBJ_TASK mark 追加 wait_target/waiters/resume_value；挂起快照三缓冲（stack/pending_ex/pending_ret）与 waiter 列表经带内部 owner 的**条件** buffer-root 成根（owning 任务被标记期间生效——失根等待图含 waiter/wait_target 环可整体回收）；destroy 先注销条件 root 再 free 快照/waiter 缓冲（无悬挂注册表项）；`j_rt_free` 语义不变（运行中 abort）。

**尚未实现（后续阶段）**：signal/事件循环/完整异步标准库、线程/真并行、超时/任务组/优先级/wait-all/wait-any、闭包/upvalue、**完整编译器前端（lexer/parser/sema/代码生成/CLI——明确后置，由用户后续用 Jadeer 自写；RN-I-A/RN-I-B 契约即其稳定目标面）**、快照（JTaskSnapshot）序列化与多模块镜像/导入表/惰性加载/压缩加密（RN-I-B v1 非目标，沿版本递增演进）、反射/动态语言特性；int 内联 i64 快路径与 BigInt 自动提升（JV_INT 保留）、float↔BigInt 互转（from_double、浮点指数 pow）、三参 pow/modpow 与 sqrt/gcd 等数学函数、非十进制 parse/格式化输出（RN-H 契约 §15 非目标）；String 多标量子串/大小写/编解码转换（单标量 `str.len`/`str.at` 与 `str.starts_with`/`str.ends_with` 已由 §18 提供；§19 追加只读的 `str.utf8_bytes` UTF-8 字节展开）；容器迭代器协议、深拷贝、值级序列化、并发；平台侧（RN-G 契约 §15 非目标）：网络/socket/TLS/HTTP、通用 FFI/dynamic loading、异步 I/O、stdin 读取、字节模式文件读与流式/随机访问 I/O、mkdir/rmdir/unlink/rename 等文件系统变更与元数据 API、路径词法处理/规范化、环境变量写入、可注入 fake 时钟、OS 错误细节（errno/GetLastError）查询、GUI、完整 stdlib（print/格式化层）；工具侧（A1/A2 契约 §14 非目标）：.jbc 汇编器/编码器、`--trace` 指令 trace 与 `--list-functions`、`--json` 机器可读输出、精细违规诊断（规则号/偏移）、diff/compare 子命令、多文件批处理/stdin；宿主侧（RN-J 契约 §14 非目标）：自定义/第三方宿主 builtin 表、从字节码加载镜像（`bc.load` 类 builtin）与从字节码构造模块（builder-from-bytecode ABI，即新编译模块落盘通道）、builtin 浮点/通用格式化与字符串 parse（十进制 int/bool→String 已由 §18 提供；§19 的 `num.float_bits` 只是 binary64 的 8 字节小端位模式视图，不是格式化）、可捕获的 arity/tag 错误（恒 VM 内部通道）、caps 能力强制与权限沙箱（`--no-builtins` 全有/全无是唯一注入开关）。

### async v1 事件循环（2026-12-26，t3/t4 追加）

> 上列"尚未实现"是更早批次的状态；语言级 async/await、`Task[T]`、单线程协作式事件循环与
> `std.async` 最小 API 已由本批交付。完整冻结语义见
> [`../docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md`](../docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md)，
> 用户文档见 `../docs/JADEER_LANGUAGE_GUIDE.md` §21，t4 报告
> `../docs/JADEER_ASYNC_EVENT_LOOP_API_REPORT_2026-12-26.md`；最终集成/固定点/复测见
> [`../docs/JADEER_ASYNC_EVENT_LOOP_INTEGRATION_REPORT_2026-12-26.md`](../docs/JADEER_ASYNC_EVENT_LOOP_INTEGRATION_REPORT_2026-12-26.md)。

- **语言面**：函数体出现 `await` 即隐式协程，调用得到惰性 `Task[T]`（wrapper 返回 PENDING Task，
  body 名为 `<name>$async`）；`await` 挂起/恢复/异常重抛；`from std.async import spawn, sleep, yield_now`
  是唯一用户 API（`spawn[T]` 只启动 PENDING，否则可捕获 `TypeError`；`sleep(ms)` 返回已 armed 的
  TIMED timer task；`yield_now()` 返回零步完成的 immediate task）。`async` 修饰符只允许用于
  abstract/interface 无体方法契约。细节与 v1 限制见语言指南 §21。
- **运行时**（t3）：`JTaskKind` 三值、`JTask` 尾部 `kind@176/timer_deadline@184/timer_seq@192`
  （sizeof 200）、`JT_TIMED=7`、`JState.async`（`JAsyncState`）；timer 队列三并行数组按
  `(deadline, seq)` 升序并作为**无条件 buffer root**；虚拟时钟只在就绪 FIFO 空时跳到最早
  deadline；ready FIFO + waiter 唤醒顺序沿用 RN-E/RN-F。helper（immediate/timer）出队后零步
  COMPLETED(result=JV_NULL)；`j_task_drive` 不推进 timer，`j_task_await`/`j_async_run_main` 推进；
  TIMED 可经 C 层 `j_task_cancel` 取消（语言面无取消 API）。`j_async_run_main`：入口任务 +
  返回 Task 的 adopt 一次 + 主成功 drain 至 FIFO/timer 空 + 主失败不 drain + 静默死锁
  `last_error={DEADLOCK,JV_NULL,0,0}` + 全局步数预算（`vm.c` 单点扣减，仅 loop_active 时）。
  `j_rt_free` 释放 timer 三数组。
- **host builtins 追加**：id 149 `async.new_task`(variadic, min arity 1)、150 `async.try_start`、
  151 `async.sleep`、152 `async.yield_now`；计数 148/9/157 → **152/9/161**，
  `J_HOST_CAP_ASYNC=1u<<13`；`print` 对 `JV_TASK` 渲染 `<task>`。旧 148 行不变，`.jbc` v3 /
  opcode / validator 零变更。
- **CLI**：`jadeer-vm`（及 `jadeer run` 拉起的它）唯一入口从 `j_vm_run` 换成
  `j_async_run_main`，因此协程 `main`/`--entry <协程名>` 自然被 adopt 等待，同步 main 也能
  `spawn` 后台任务并在完成后 drain；退出码 0（OK）/1（UNCAUGHT）/5（deadlock、step-limit 与
  其它内部错误）沿用既有分派。同步程序行为/输出不变；`--no-builtins` 下 async 镜像在 load 期
  报 missing builtin（exit 3）。
- **示例**：`../examples/async_hello.jde`（`hello jadeer`）与
  `../examples/async_event_loop.jde`
  （`A1 B1 T1 M T2 B2 A2`，确定输出）——`jadeer run examples/async_event_loop.jde`。
- **测试**：`test_async_event_loop`（R-ASY/G-ASY 白盒，t3 新增）、`test_async_cli_e2e`
  （真实 `jadeer`/`jadeer-vm` 的 E-ASY 端到端，t4 新增）；root ctest 共 **48** 项。
- **v1 限制**：无真实 sleep（`std.time.*` 仍是真实时钟）、无 `await sig`/协程 signal handler、无
  `CancelledError`/超时/任务组、无 `is/as Task[...]`、lambda 内无 await、变参协程不支持；
  协程错误位置显示 `<name>$async`（且既有行表策略下无行表函数显示 `:0`）。

## 构建与测试（MSVC x64-Debug）

在 Visual Studio 2022 开发者命令行（VsDevCmd -arch=x64）中：

```
cmake -S runtime-native -B runtime-native/out/build/x64-Debug
cmake --build runtime-native/out/build/x64-Debug --clean-first
ctest --test-dir runtime-native/out/build/x64-Debug --output-on-failure
```

测试目标：`test_gc`、`test_values`、`test_bigint`、`test_collections`、`test_objects`、`test_callable`、`test_vm`、`test_exceptions`（RN-D）、`test_tasks`（RN-E）、`test_suspend`（RN-F）、`test_platform`（RN-G）、`test_bigint_arithmetic`（RN-H）、`test_vm_language`（RN-I-A）、`test_bytecode_format`（RN-I-B）、`test_vm_runner`（A1 运行器，argv[1] 接收 `$<TARGET_FILE:jadeer-vm>`）、`test_jbc_tool`（A2 检查工具，argv[1] 接收 `$<TARGET_FILE:jadeer-jbc>`）、`test_host_builtins`（RN-J 宿主 builtin 层）（当前 **17/17 通过**；各阶段收尾记录见对应契约文档最终验证记录节，如 `../docs/RUNTIME_NATIVE_VM_CORE_CONTRACT.md` §14、`../docs/RUNTIME_NATIVE_EXCEPTIONS_CONTRACT.md` §14、`../docs/RUNTIME_NATIVE_TASKS_CONTRACT.md` §14、`../docs/RUNTIME_NATIVE_SUSPEND_CONTRACT.md` §18、`../docs/RUNTIME_NATIVE_PLATFORM_CONTRACT.md` §17、`../docs/RUNTIME_NATIVE_BIGINT_ARITHMETIC_CONTRACT.md` §17、`../docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md` §17、`../docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md` §18、`../docs/JADEER_VM_RUNNER_CONTRACT.md` §17、`../docs/JADEER_JBC_TOOL_CONTRACT.md` §17 与 `../docs/JADEER_HOST_BUILTINS_CONTRACT.md` §16）。

### 独立验证测试

`tests/independent/` 自包含，可在不依赖根 CMakeLists 的情况下单独构建与验证：

```
cmake -S runtime-native/tests/independent -B runtime-native/out/build/x64-Debug-independent -G "Visual Studio 17 2022" -A x64
cmake --build runtime-native/out/build/x64-Debug-independent --config Debug --clean-first
ctest --test-dir runtime-native/out/build/x64-Debug-independent -C Debug --output-on-failure
```

当前 **65/65 通过**（test_rna_value/bigint/string/gc + test_rnb_hash/array/tuple/dict/set/gc + test_rnc_class/object/function/callable/gc + test_vm0_value/exec/call/error/gc + test_rnd_throwable/exec/finally/error/gc + test_rne_task/sched/exc/gc + test_rnf_await/yield/snapshot/error/gc + test_rng_file/dir/stdio/process/error/gc + test_rnh_divmod/pow/bits/shift/i64/errors/gc + test_rnia_containers/object/method/global/arith/error/gc + test_rnib_format/roundtrip/validate/file/gc/deep + test_rnj_registry/call/format/error/gc（RN-J 单元层）；RN-H 合计 705,083 checks）。注意：该目录为 VS 多配置生成器，ctest 必须带 `-C Debug`；`rnh_anchor_gen.py`/`rnh_python_anchors.h`/`rnh_diff_driver.c`/`rnh_fresh_diff.py` 为 dev-only CPython 差分工具（契约 §12.0.4 验证者工具），不在 ctest 目标内。

### 工具独立验证测试（A1/A2）

两个工具各带自包含独立套件（直编 `../../src/*.c` 静态库、只读编译 `tools/` 对应工具源为私有可执行；不修改 src/include/根 CMakeLists/docs；判据唯一来源 = 对应契约 + 公开 API）：

```
cmake -S runtime-native/tests/vm-runner-independent -B runtime-native/out/build/x64-Debug-vm-runner-independent -G "Visual Studio 17 2022" -A x64
cmake --build runtime-native/out/build/x64-Debug-vm-runner-independent --config Debug --clean-first
ctest --test-dir runtime-native/out/build/x64-Debug-vm-runner-independent -C Debug --output-on-failure
```

```
cmake -S runtime-native/tests/jbc-tool-independent -B runtime-native/out/build/x64-Debug-jbc-tool-independent -G "Visual Studio 17 2022" -A x64
cmake --build runtime-native/out/build/x64-Debug-jbc-tool-independent --config Debug --clean-first
ctest --test-dir runtime-native/out/build/x64-Debug-jbc-tool-independent -C Debug --output-on-failure
```

当前 **5/5 + 5/5 通过**（test_vmri_cli/entry/load/errors/gc + test_jci_cli/info/dump/validate/gc；判据矩阵见两契约 §13，收尾记录见两契约 §17）。

### 宿主 builtin 独立验证测试（RN-J）

`tests/host-builtins-independent/` 自包含（直编 `../../src/*.c` 静态库 + **钉定单源**编译 `tools/vm_runner.c` 与 `tools/jbc_tool.c` 为私有可执行；不修改 src/include/根 CMakeLists/docs/tools）：

```
cmake -S runtime-native/tests/host-builtins-independent -B runtime-native/out/build/x64-Debug-host-builtins-independent -G "Visual Studio 17 2022" -A x64
cmake --build runtime-native/out/build/x64-Debug-host-builtins-independent --config Debug --clean-first
ctest --test-dir runtime-native/out/build/x64-Debug-host-builtins-independent -C Debug --output-on-failure
```

当前 **4/4 通过**（test_hbi_runner / test_hbi_tool / test_hbi_smoke / test_hbi_gc；含 bootstrap-like 自复制 smoke——程序经 `bc.save_file` 产出与原镜像逐字节相同的副本不动点；契约 `../docs/JADEER_HOST_BUILTINS_CONTRACT.md` §12/§13）。

## 工具（A1/A2）：jadeer-vm 与 jadeer-jbc

C11、无第三方依赖、单线程；契约：`../docs/JADEER_VM_RUNNER_CONTRACT.md`（A1，含 §16 Errata-C1/C2/C3 与 §17 集成记录）与 `../docs/JADEER_JBC_TOOL_CONTRACT.md`（A2，含 §16 Errata-J1/J2/J3 与 §17 集成记录）。

### jadeer-vm —— .jbc 运行器

```
jadeer-vm <module.jbc> [options] [-- <args>...]
  --entry <name>                    入口函数名（默认 main；首个同名注册匹配；arity 必须为 0）
  --max-steps <n|unlimited>         VM 步数预算（0 = 默认 10000000）
  --max-depth <n|unlimited>         VM 调用深度上限（0 = 默认 256）
  --max-stack-slots <n|unlimited>   VM 栈槽上限（0 = 默认 1048576）
  --no-builtins                     不注入宿主 builtin；引用 builtin 的 v2 镜像会加载失败
  --help / --version
```

> 上列是当前 `jadeer-vm --help` 的选项概览（原文：`--no-builtins` 为 "Run without host builtins; v2 images that reference builtins fail to load."；帮助并说明 `fs/stdout/stderr/proc/time/bc/str/num/bytes` 类宿主 builtin 默认注入、`--no-builtins` 不注入任何，且**不打印 builtin 个数**）。当前默认注入的核心表为 26 个 builtin（见下）。

- `--` 之后的参数经 `j_process_set_args` 注册给程序（程序内经 `j_process_args` 可见）；runner 自身选项与模块路径对程序不可见。
- 默认注入核心表 26 个宿主 builtin（`J_HOST_ABI_VERSION=1`：RN-J 冻结 id 1..14 原样保留，追加 id 15 `fs.write_bytes` / id 16 `fs.read_bytes`，见契约 §17；再追加 id 17..22 `str.len`/`str.at`/`str.starts_with`/`str.ends_with`/`str.from_int`/`str.from_bool`，见契约 §18；再追加 id 23 `str.utf8_bytes` / id 24 `num.float_bits`，见契约 §19；再追加 id 25 `bytes.concat` / id 26 `bytes.fnv1a64`，见契约 §20）；`--no-builtins` 注入空表——v1 程序照常运行，v2 builtin 程序加载失败（exit 3 `missing builtin`）。工具版本 `jadeer-vm 0.2.0`（RN-J 修订）。
- 入口返回值完全丢弃（不映射退出码）；不驱动任务（含 await/yield 的程序按 `bad-state` 运行时错误退出）。
- 退出码：0 成功；1 未捕获异常（stderr 显示 `Uncaught <Class>[: <msg>]` + `  at <fn>:<line>` + 逐级 `Caused by:`）；2 用法错误；3 加载失败（文件不存在/i-o 错误/超 64 MiB/不支持版本/坏镜像/缺失 builtin，诊断 `jadeer-vm: cannot load module '<path>': <reason>`）；4 入口缺失或 arity≠0；5 运行时错误（类型/arity/栈溢出/步数等，`jadeer-vm: runtime error <code-name> at <fn>:<line>`）。
- Windows 命令行经宽字符→CP_UTF8 转换；输出原始字节、LF 行尾；诊断带前缀 `jadeer-vm: `。

### jadeer-jbc —— .jbc 检查工具（绝不执行字节码）

```
jadeer-jbc <info|validate|dump> <module.jbc> [options]
  --max-depth <n>        值视图内联深度上限（0..1024，默认 4；仅 dump）
  --max-items <n>        容器内联条目上限（0..1048576，默认 8；仅 dump）
  --max-string <n|unlimited>
                         字符串渲染字节上限（默认 64；仅 dump）
  --help / --version
```

- `info`：header（magic/version/flags/checksum/pool_count/root_index）、池 tag 计数（v1 = 11 值 tag；v2 镜像 counts 行追加 `builtin=<n> hostclass=<n>`）、模块/函数/类/全局枚举。工具版本 `jadeer-jbc 0.2.0`（RN-J 修订：v1/v2 双形态解析）。
- `validate`：权威验证（`j_bc_load` 门禁）；合法 → stdout `valid <path>`（exit 0）；非法 → stderr `jadeer-jbc: invalid bytecode image '<path>'`（exit 4）；版本/魔数类 → `unsupported .jbc version`（exit 3）。
- `dump`：全池清单（v1 11 tag 记录行；v2 追加 `builtin`/`hostclass` 记录行与 `builtin("fs.read_text")`/`hostclass("HostNotFound")` 值视图）+ 函数反汇编（opcode 名 + 操作数 + 常量/局部/跳转/计数/槽位注解）+ RLE 行表 + 异常表（start/end/handler/kind/class）+ 类字段/方法/trait/接口/静态与全局元数据；同镜像同选项输出逐字节确定（float 为 IEEE 位模式 16 位小写 hex）。
- 退出码：0 成功（validate 合法）；1 保留未用；2 用法错误；3 文件/加载错误（含 0 字节文件/坏 magic/坏版本 → `unsupported .jbc version`；镜像引用未注入的 builtin/Host 类名 → `jadeer-jbc: missing builtin '<path>'`）；4 镜像非法；5 工具内部错误（输出失败/内存不足）。
- 镜像只读（无 save 通道）；64 MiB 读前拒绝；16 MiB 单串、120000 层深链、环拓扑均安全（池平铺 + 深度收敛）。

示例（模块经公开 builder API 生成 .jbc 后）：

```
jadeer-jbc validate app.jbc                  # stdout: valid app.jbc（exit 0）
jadeer-jbc info app.jbc                      # header/counts/functions/classes/globals
jadeer-jbc dump app.jbc --max-depth 6 --max-items 12 --max-string 128
jadeer-vm app.jbc                            # 默认入口 main（exit 0/1/3/4/5 见上）
jadeer-vm app.jbc --entry other --max-steps 100000 -- a b c
jadeer-vm app.jbc --no-builtins                # 零 builtin 运行（v1 程序照常；v2 builtin 程序 exit 3 missing builtin）
```

## 使用要点

- 所有堆对象（BigInt/String/容器/class/object/function/callable/字节码函数/模块）由 `JState` 的 GC 拥有；调用方只持 `JValue` 句柄，永不手动 free。
- 任何持有指针的 `JValue` 在分配间隙必须 root（`j_root_push`）；容器元素随容器存活，不需单独 root；rooted object/callable 使其 class/字段/子对象整体存活。
- OOM 与非法操作（tag/kind 不匹配、越界、空 pop、base 环、bind 已绑定 callable 等）为编程错误：`abort()`；仅校验类错误（非法 UTF-8、数字解析、不可哈希键、动态调用 arity 不符 `JR_ERR_ARITY`）通过 `JResult` 返回且无副作用。
- VM-0 入口：`j_vm_run(s, fn, args, argc, out)`（fn 须为 JV_BYTECODE_FN 且 argc==arity）；递归经 `j_vm_function_set_const` 把函数句柄写进自身常量池；原生 JFunction/JCallable 句柄放入常量池即可被 `JO_CALL` 调用（receiver 不注入 args）。运行期 VM 栈由内部 buffer-root 保护，宿主无需额外 root。
- VM-0 错误模型：类型违规/不可调用/arity 不符/栈违规（上下溢、深度/槽位超限）/步数耗尽/校验失败 = 可恢复 JResult + 整次 unwind（`j_vm_last_error` 查 fn/ip/line）；OOM 与非法操作（句柄 tag/kind 不匹配、嵌套 `j_vm_run`、run 中改常量/行表、run 中 `j_rt_free`）为编程错误 `abort()`。
- 异常（RN-D）：`j_throwable_new(cls, message, cause)` 构造（类层次由宿主 `j_class_new` 定义，无内建根类）；抛出值经常量池预置（`LOAD_CONST` + `JO_THROW`）或原生回调返回 `JR_ERR_THROWN`（`*out` 带 throwable）；异常表 `j_vm_function_set_ex_table` 一次性设置、内层窗口排前；handler 以异常为唯一操作数（典型首指令 `STORE_LOCAL`）、finally 体操作数区为空且以 `JO_END_FINALLY` 结束（正常路径作者路由跳入）。运行期在途异常/挂起返回由内部 pending 缓冲根保护，宿主无需额外 root。
- 任务（RN-E）：`j_task_new(fn, args, argc)`（fn 须为 JV_BYTECODE_FN 且 argc==arity）→ `j_task_start`（入就绪 FIFO 尾）→ 宿主主循环 `while ((t = j_task_drive(s)) != JV_NULL)` 或 `j_task_await(t, &out)` 直接取结果；交付约定见上（`JR_ERR_UNCAUGHT` + `*out`=throwable / `JR_ERR_CANCELLED` / 其它错误码）。活动 VM run 内（含原生回调）可创建/启动/取消/读任务，但 drive/await 会 abort；在队任务由 FIFO 根保护，PENDING/终态任务宿主长期持有须 root。RUNNING 任务不可取消；RN-F 起任务可挂起，见下条。
- 任务（RN-F）：任务体可用 `JO_AWAIT`（弹栈顶 JTask 目标：PENDING 自动 start；非终态 → 挂起 WAITING，目标终态后按 FIFO 尾唤醒并在 await 点交付：结果压栈 / 目标 throwable 重注入异常表 / 目标内部码·CANCELLED 整片 unwind 不查表）与 `JO_YIELD`（void 让出、重入队尾）。每 drive 一个切片、每片满步数预算（limits live）；await/yield 可位于 try/except/finally 内，异常/返回挂起态跨挂起保真；cancel WAITING 即弃快照（finally 不执行）并唤醒其等待者收 `JR_ERR_CANCELLED`；自等待/等待链环 → `JR_ERR_DEADLOCK`（快速失败不查表）；宿主 `j_task_await` 在 FIFO 清空而目标未终态 → 同码（last_error 不写）；`drive==JV_NULL` + 存在非终态任务 = 调度卡死可观测。WAITING/持快照 READY 任务宿主长期持有须 root（失根即随等待图整体回收）。
- key/集合元素可哈希类型：NULL/BOOL/FLOAT（±0 归一、NaN 拒绝）/BIGINT/STRING；哈希为冻结的 FNV-1a 64 位。JObject/JFunction/JCallable/JBytecodeFunction 不可哈希、按指针身份相等，可存入 array/tuple 但不可作 dict/set 键。
- BigInt 数值运算（RN-H）：`j_bigint_div`（floor）、`j_bigint_mod`（余数符号随除数）、`j_bigint_divmod`、`j_bigint_pow`（指数 BigInt ≥0、`0**0==1`）、`j_bigint_and/or/xor/inv`（无穷二进制补码）、`j_bigint_shl/shr`（`>>` floor、计数 BigInt ≥0）、`j_bigint_fits_i64`/`j_bigint_to_i64`；可恢复错误三码——除零 `JR_ERR_DIV_ZERO`、负指数/负移位 `JR_ERR_BAD_VALUE`、i64 越界与幅度超限 `JR_ERR_RANGE`，均零副作用（对象数不变、out 不写）；pow/shl 结果受 `J_BIGINT_MAX_LIMBS`（2^24 limbs）预检约束；root 纪律同既有 API（操作数与结果过分配间隙须 root）；结果恒为新规范对象、操作数不可变、同句柄可传多参数。
- 平台层（RN-G）：路径与 env 名是 **UTF-8 显式长度键**（`const char* + size_t`，非 C 串约定）；空/嵌入 NUL（永不截断）/非法 UTF-8/超 4096 字节/env 名含 `'='` → `JR_ERR_BAD_ARG`（任何 OS 调用之前，零副作用）。读文件用 `j_fs_read_string`（内容须合法 UTF-8，否则 `JR_ERR_INVALID_UTF8` 且不建对象）；原始字节读取用公开 `j_fs_read_bytes`（任意内容含 0x00/0x80..0xFF/非法 UTF-8 → 长度与内容一致的 `Array[int]`，每字节一个 0..255 BigInt；不做 UTF-8 校验，上限 16 MiB，超限→`JR_ERR_RANGE`，缺失/目录/坏路径键映射同 `j_fs_read_string`）；`j_fs_exists`/`j_fs_is_dir` 缺失返回 `JR_OK` + false（查询语义，非错误）；`j_fs_list_dir` 返回条目名 `Array[String]`（失败路径零对象；返回句柄按既有 root 规则持有）。stdout/stderr 是原始字节通道（默认写 C 运行时流，len==0 为无操作；测试用 `j_io_set_*_sink` 注入捕获，sink 返回码原样透传）。argv 须宿主注册：`j_process_set_args` 每进程恰一次（重复 → abort），`j_process_args` 每次返回新 `Array[String]`；env 只读。平台 API 单线程契约、不写 `j_vm_last_error`、不产 throwable（语言层绑定由后续 stdlib 契约映射）。
- 语言级 opcode（RN-I-A）：builder 流程 = `j_class_new`（+ 各一次性元数据 setter：方法表/静态表/trait 名/接口表/abstract/interface）→ `j_vm_function_new`（+ `set_const`/`set_line_table`/`set_ex_table`/`set_variadic`/`set_super_target`/`set_home`，均一次性、无活动 run 时调用）→ `j_vm_run`/任务驱动。容器 opcode 全部"消费操作数、压结果"（receiver 不留栈）；`NEW_OBJECT` 只分配（字段全 JV_NULL），构造器/字段初始化器为前端指令序列；方法调用 = `LOAD_METHOD`（弹 receiver 压绑定方法）+ `CALL`（receiver 注入槽 0；原生方法不注入）；`super` = `LOAD_SUPER`（按当前函数 super_target 起查）；接口调用点用限定键 `接口名.成员名`（显式实现同键注册，运行时零回退）；静态字段经 `j_class_static_index` 的 owner 解析后以声明类句柄访问。全局 opcode 只寻址函数 home 模块（跨模块走 owner 访问器函数）；枚举 = builder 预创建单例对象 + 常量池分发（零枚举运行时机制）；`EQ` 为身份/标量通道，容器值比较用 `JO_VALUE_EQ`（深度 >256 → `JR_ERR_RANGE`）。
- .jbc 字节码格式（RN-I-B）：保存 `j_bc_save(s, module, &bytes, &len)`（输出缓冲 `j_bc_free` 释放；保存不建 GC 对象、不触发 collection，失败零副作用）→ 写文件用 `j_bc_save_file`（单次截断写；不要用 `j_fs_read_string` 读 .jbc——二进制只能经 `j_bc_load_file`）。加载 `j_bc_load`/`j_bc_load_file` 产出新 `JModule`（含全部函数/类/值）：任何可恢复失败（`JR_ERR_BAD_VERSION`/`JR_ERR_BAD_ENCODING`/`JR_ERR_UNSERIALIZABLE`/`JR_ERR_RANGE`/`JR_ERR_NOT_FOUND`/`JR_ERR_IO`/`JR_ERR_BAD_ARG`）零副作用（无新对象、out 不写）；加载成功后函数均已过 validate、全局/静态值槽为 JV_NULL（初始化由前端 init 函数执行）。格式版本 `J_BC_FORMAT_VERSION=1`：单模块镜像、严格拒绝未知 tag/flag；确定性保证 `save(load(save(M)))` 逐字节相同——适合作为编译缓存产物；常量中的原生函数/绑定方法不可序列化（跨镜像共享请经前端重新绑定）；**v2（RN-J）**：header version 接受 {1,2}，新值池记录 `HOST_BUILTIN`/`HOST_CLASS` 按**名**加载时绑定到注册表（缺失 → `JR_ERR_MISSING_BUILTIN` 零副作用），含 HOST 引用的闭包自动存 v2、否则仍 v1 逐字节不变；保存端识别注册表绑定句柄/Host 类并重发 HOST 记录（v2 roundtrip 仍逐字节不动点）。
- 宿主 builtin（RN-J）：加载含 builtin 的镜像前，宿主以 `j_host_builtins_set(s, J_HOST_SET_CORE)` 注入核心表（恰一次；`J_HOST_SET_NONE`/未配置 = 零能力）；builder 通道经 `j_host_builtin(s, "fs.read_text", 12)` 取绑定 `JV_FUNCTION` 句柄放入常量池（未知名 → `JV_NULL`）。程序侧 builtin 失败为**可捕获 Host 异常**（`HostNotFound` 等七子类，基类 `HostError` 经 `IS_KIND` 捕获；消息 `"<name>: <code-name>"`），except/finally 全语义适用；arity/实参 tag 违规仍为 VM 内部错误（整次 unwind、不查异常表）。每次 builtin 调用 = 1 步（内部工作不计步）。`bc.save_file(path)` 保存**当前最内层字节码帧**函数的 home 模块（宿主直接调用无帧 → `HostBadState`）。**自举用法**：自举编译器程序可经 builtin 读源码（`fs.read_text/list_dir`）、报错（`stderr.write`）、感知 argv/env（`proc.args/env`）、计时（`time.*`）、落盘镜像（`bc.save_file`）——前端仍待用户自写，本轮只冻结宿主边界。追加的原始字节 FS builtin：`fs.write_bytes(path, data)`（id 15，arity 2，先整体逐项校验 `Array[int]` 元素 0..255 再写；非 int 元素→`HostBadArg`、越界/超 int64→`HostRange`，失败不改旧文件）与 `fs.read_bytes(path)`（id 16，arity 1，原始字节含 0x00/非 UTF-8 均可读为等长 `Array[int]`，读取上限 16 MiB）；公开 C API `j_fs_read_bytes` 见 `include/jadeer_rt.h`，错误/limits/GC 细则见契约 §17。再追加的纯字符串/格式化 builtin（id 17..22，新描述性能力位 `J_HOST_CAP_STR`，不触碰任何 OS/sink/注册表 I/O）：`str.len(String)->int` Unicode 标量数；`str.at(String,int)->String` 0-based 标量索引返回单标量新串，负数/越界/超 int64 → `HostRange`（`str.at: range`）；`str.starts_with/ends_with(String,String)->bool` 字节精确前缀/后缀（空缀恒 true，区分大小写，不做 Unicode 归一）；`str.from_int(int)->String` 任意精度十进制（0/负数/多 limb）；`str.from_bool(bool)->String`（`true`/`false`）；arity/实参 tag 违规仍沿既有 VM 内部通道；旧 16 个 builtin/旧镜像不变。错误/limits/GC 细则见契约 §18。再追加的纯字节/位视图 builtin（id 23..24，arity 1，非 variadic，无任何 OS/sink I/O，`J_HOST_ABI_VERSION` 仍为 1，.jbc 仍为 v1/v2 且按名绑定，无新记录形态）：`str.utf8_bytes(String)->Array[int]`（id 23，`J_HOST_CAP_STR`，返回该字符串的 UTF-8 字节 0..255 的新 `Array[int]`，长度 == 字节数；无 BOM、空串→空数组、嵌入 NUL 保留、CJK/emoji/4 字节标量逐字节精确；只读入参）；`num.float_bits(float)->Array[int]`（id 24，新描述性能力位 `J_HOST_CAP_NUM=1u<<6`，返回 IEEE-754 binary64 的 8 字节小端位模式：±0、NaN 载荷、±Inf、次正规数逐位保留）；二者 tag/arity 违规恒走 VM 内部通道（`JR_ERR_BAD_TAG`/`JR_ERR_ARITY`，`*out` 不动），无新异常类/错误码。再追加的纯字节序列 builtin（id 25..26，arity 1，非 variadic，无任何 OS/sink I/O，`J_HOST_ABI_VERSION` 仍为 1，.jbc 仍为 v1/v2 且按名绑定，无新记录形态，新描述性能力位 `J_HOST_CAP_BYTES=1u<<7`）：`bytes.concat(Array[Array[int]])->Array[int]`（id 25，按 parts 顺序展平为新 `Array[int]`，空 parts→空数组，空内层数组跳过，元素 0..255；内层非 Array/非 int 元素→`HostBadArg`（`bytes.concat: bad-arg`），越界/超 int64→`HostRange`（`bytes.concat: range`），先整体校验再分配结果）；`bytes.fnv1a64(Array[int])->int`（id 26，标准 FNV-1a 64-bit，offset basis 14695981039346656037、prime 1099511628211、按无符号 64-bit 掩码，返回非负 BigInt，与旧 `fnv1a64` 逐位一致；非 int 元素→`HostBadArg`（`bytes.fnv1a64: bad-arg`）、越界/超 int64→`HostRange`（`bytes.fnv1a64: range`））；两条外层非 Array/tag 违规与 arity 违规仍走 VM 内部通道（`JR_ERR_BAD_TAG`/`JR_ERR_ARITY`，`*out` 不动），入参只读、结果每次新建，无新异常类/错误码；核心表 26 builtins / 34 槽（`slots[0..25]` 绑定句柄、`slots[26..33]` Host 类）。

## 平台限制与验证状态（RN-G）

- **验证平台**：Windows MSVC x64（VS 2022，`/W4 /permissive- /utf-8` 零警告）。POSIX 分支为契约冻结的可移植实现面：WSL GCC 15.2.0 下 `-std=c11 -Wall -Wextra -Wpedantic` 零警告、独立套件 40/40（t6 修复 `rng_check.h` 补 `<fcntl.h>` 后）；其它平台/编译器未经冻结验收命令背书（不支持的平台编译期 `#error`）。
- **单线程契约**：平台 API 非线程安全，同一 `JState` 的调用须宿主串行化；argv 注册表与时钟为进程全局（对一切 JState 可见），sink 注册表为每 JState；无锁、无原子（沿全库约定）。
- **工作目录**：运行时不追踪/不改变工作目录（无 chdir/getcwd API）；相对路径由 OS 相对进程 CWD 解析；路径按字节透传，不做规范化/大小写折叠/Unicode 归一，Windows 侧仅 `CP_UTF8` 宽字符转换（永不 ANSI 代码页）。
- **已知开放项留档**：F-1（`rng_check.h` POSIX 块缺 `<fcntl.h>`，仅影响 POSIX 主机独立套件构建）已由 t6 修复并入树；旧阶段部分独立测试头/测试文件在 POSIX GCC 下仍有非阻塞警告（t6 范围外）；`JPlatform` 尾部 `reserved@32` 槽为保留字段（Erratum-G1），宿主不得使用。

## 源码结构

`include/jadeer_rt.h`（公开 API）· `src/runtime_internal.h`（冻结内部布局，含 `struct JState`/`JVm`/`JTask`/`JTaskSnapshot`/buffer-root 注册表/`JPlatform` sink 注册表）· `src/{gc,value,array,bigint,string,value_hash,tuple,dict,set,class,object,function,vm,throwable,task,lang_ops,bc_format}.c`（function.c 含 JCallable；vm.c 含字节码函数/模块/VM 执行、异常派发与切片挂起/恢复；throwable.c 含 JThrowable；task.c 含 JTask、就绪 FIFO 调度、唤醒协议与取消扩展；bigint.c 含 JBigInt——RN-A 基础 + RN-H 除法/取模/乘方/位运算/移位/i64 转换 + RN-I-A `j_bigint_to_double`；lang_ops.c 含 RN-I-A 语言级 opcode 执行与 JClass/JModule/JBytecodeFunction 元数据扩展 API；bc_format.c 含 RN-I-B .jbc 序列化/加载/校验五 API 与 RN-J v2 HOST 记录/绑定/最小版本发射）· `src/host_builtins.h` + `src/host_builtins.c`（RN-J：每 JState builtin 注册表、调用桥、26 builtin 实现（id 1..26；追加 fs.write_bytes/fs.read_bytes、str.len/at/starts_with/ends_with/from_int/from_bool、str.utf8_bytes/num.float_bits 与 bytes.concat/bytes.fnv1a64）、Host 异常类、核心表）· `src/platform.h` + `src/platform.c`（RN-G：port 层 `jpl_*` 与公开 `j_fs_*`/`j_io_*`/`j_process_*`/`j_time_*` 包装器，全部平台条件编译与 OS 头仅在此）· `tools/vm_runner.c`（A1/RN-J：`jadeer-vm` 0.2.0 运行器，含 builtin 注入与 `--no-builtins`，仅 include 公开头）· `tools/jbc_tool.c`（A2/RN-J：`jadeer-jbc` 0.2.0 info/validate/dump 检查工具（v1/v2），仅 include 公开头 + C stdio）· `tests/`（主仓 17 个 ctest 目标，含 test_host_builtins）· `tests/independent/`（RN-A…RN-J 独立验证，65 目标，含 5 个 test_rnj_*）· `tests/vm-runner-independent/` 与 `tests/jbc-tool-independent/`（工具独立验证，各 5 套件）· `tests/host-builtins-independent/`（RN-J 端到端独立验证，4 套件）。

---

## VM v3 call-centric 实现后记（t3 core-dev，2026-12-26；追加式）

- `.jbc` 现在**只接受 v3**：`j_bc_load*` 对 v1/v2 返回 `JR_ERR_BAD_VERSION`；`j_bc_save*` 恒写 version=3（头/记录层/FNV 校验与 v2 同构）。新增 `J_BC_FORMAT_VERSION_3=3`、`J_BC_CURRENT_FORMAT_VERSION`。
- 新增 `src/intern.c`（名字 intern 表，GC 根）与字符串哈希缓存（`sizeof(JString)=72`）；`JClass` 追加 `method_index/method_index_cap`（`sizeof(JClass)=176`），`j_class_resolve_method` 用开放寻址索引沿 base 链解析，`j_class_find_method` 同步改走 resolve。加载期 intern 类/字段/方法/static/trait/模块/全局/函数名及名字常量；`JADEER_INTERN=0` 可关闭（索引仍按内容比较，结果不变）。
- 新增 `JO_CALL_METHOD=0x4F`、`JO_CALL_SUPER=0x50`（operand=`(argc<<16)|name_ci`；0x51 起保留）。字节码方法调用由 `vm_enter_frame` **原地**进帧：receiver 前缀上移一位，无 per-call `malloc/free`、无 `JBoundMethod`；native 方法只传声明实参（不注入 receiver）；spread/回退/BIND_METHOD 路径仍物化 BoundMethod。`JBytecodeFunction` 在 offset 89 的既有填充字节加 `frame_flags`（sizeof 仍 152）：fast/slow 由 ex_count||variadic 派生，fast 不写 pending、slow 弹出复位；`JO_ARRAY_POP`/`j_array_pop` 清空被弹槽。
- 编译器 `compiler/src/bytecode/emitter.jde`：写 version=3；super/new `_init`/iface_method/method/iface 属性/with enter+exit/aug 赋值/扩展调用（含 new `_init`）全部发 `CALL_METHOD`/`CALL_SUPER`；D-07 回退（argc>255 或 name_ci>65535）发旧 `LOAD_METHOD/LOAD_SUPER + CALL`。spread 调用保持 `LOAD_METHOD + CALL_TUPLE`。`test_vm_v3_call` 新增并注册 ctest（根套件共 46 项）。
- 工具：`jadeer-vm 0.3.0`、`jadeer-jbc 0.3.0`、`jadeer --version` 输出 `jadeer 1.0.0` + `VM 0.3.0` 两行；jbc 工具 opcode 名/注解扩到 0x50；旧版本诊断按合同 §4.4。统一 CLI 在运行 VM 前预检 stage1 头（version!=3 → 提示重跑 bridge）。
- 自举：`scripts/selfhost-bootstrap.ps1` 新增 `-BridgeVm <旧 jadeer-vm>` / `-BridgeSeed <旧 v2 seed>`；旧编译器产出的 v2 记录层镜像由脚本把版本字改为 3 并重算 FNV-1a（格式层逐字节同构），然后每个 stage 断言 `JADEERBC`+v3。其余 stage 用 `-Vm`。本次新固定点：`build/selfhost/stage1.jbc = stage2 = stage3 = 1,372,098 B / 0E0D659E99BD2A0E8353605CEFC29206A5D72CDB54068DD580A4CEB0389C0880`（previous seed `build/v3-bridge/seed-v2.jbc = 1,399,284 B / 513A739D…A57479`；bridge raw stage1 `AC6D9C2D…AD6F` 保存在 build/v3-bridge/）。
- 回归更新：`test_vm_profile` 的 v3 正期望（intern_hits、无 frame_bind malloc、索引探测数）；`test_bytecode_format` 的 v3 版本门与规范图重存断言；`test_host_builtins`/`test_tuple_from_array` 的保存版本；`test_vm_runner`/`test_jbc_tool`/CLI 的版本串与诊断；GC “只允许 intern 名字存活”断言统一为 `j_gc_object_count(s)==jadeer_v3_interned_count(s)`（helper 用公开 `j_gc_stats().interned_strings`）。
- 本次未做（后续任务）：`JString` SSO/rope、Dict/Set u32 索引与单遍删除、Array 内联（C1，条件项）、GC 调参（Commit C）。`J_HOST_ABI_VERSION` 保持 1（148 builtins/9 Host 类/157 slots）。
