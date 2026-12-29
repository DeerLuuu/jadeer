# Jadeer 自举前端 TODO List

> 项目目录：`S:\jadeer\compiler\`  
> 创建日期：2026-12-19  
> 目标：用 Jadeer 自己编写编译器前端，逐步完成自举固定点。
>
> 当前状态：`compiler/` 已有基础骨架与 `src/main.jde` 占位；Rust 参考实现已完成 Stage 1–8C-min；native 运行时/VM/`.jbc`/运行器/Host Builtins（RN-J）已就绪；Jadeer 前端主体尚未开始。

---

## 0. 开工前先冻结的决策

- [x] 在 `S:\jadeer\compiler\` 建正式前端项目。
- [x] 明确第一阶段只实现 **bootstrap 子集**：建议 Stage 1–7B + 8A `Callable`。
  - 先不做 8B `async/Task/signal`、8C-min `prompt/@export/@tool`；
  - 这些等编译器能自举后再补，最终仍要与 Rust Stage 1–8C-min parity。
- [x] 明确 **stage0 运行方式**：前端源码先由 Rust 参考解释器运行：

  ```powershell
  cargo run --manifest-path runtime\Cargo.toml -p jadeer-cli -- run compiler\src
  ```

  > Rust 解释器只用于开发期的语法/逻辑/oracle 测试；它不能调用 RN-J Host Builtins，也不作为长期 `.jbc` 发射通道。实际前端运行在 native VM 后，由 Host Builtins 直接读源码/写诊断/写 `.jbc`。

- [x] **后端 Host Builtins / Native Call ABI（RN-J）已就绪**：前端 emitter **直接面向 `.jbc`**；不再设计/实现文本 IR/JSON 外部中间层或独立发射桥。
  - 前端/自举编译器在 native VM 中直接使用 RN-J Host Builtins：`fs.read_text`/`fs.write_text`/`fs.list_dir`/`exists`/`is_dir`、stdout/stderr、`argv`/`env`、`time`、`bc.save_file`；
  - 代码/字节码发射由前端直接构造 `JBytecodeFunction`/`JModule` 并通过 `bc.save_file` 落盘 `.jbc`。
- [ ] 确定 **首个可在 `jadeer-vm` 运行的前端编译器引导产物（stage0 入口）** 如何产生；这是引导入口问题，不是运行时发射桥：Host Builtins 已具备，前端不再引入独立 IR/bridge 作为长期方案。
- [ ] 把“当前 Rust 参考实现是语义 oracle”写进项目 README：诊断、接受/拒绝、运行输出都以它比对。
- [ ] 约定源码目录/模块命名（例如 `lexer`、`parser`、`ast`、`sema`、`hir`、`bytecode`、`diagnostics`、`builtins`、`main`）。

---

## 1. 先读/整理规范（不要边猜边写）

- [ ] [SPEC.md](../docs/SPEC.md)：语言最终规范；
- [ ] [JADEER_LANGUAGE_GUIDE.md](../docs/JADEER_LANGUAGE_GUIDE.md)：语法/示例；
- [ ] Rust 前端契约：
  - [LEXER_CONTRACT.md](../docs/LEXER_CONTRACT.md)
  - [PARSER_CONTRACT.md](../docs/PARSER_CONTRACT.md)
  - [SEMA_CONTRACT.md](../docs/SEMA_CONTRACT.md)
  - [HIR_CONTRACT.md](../docs/HIR_CONTRACT.md)
  - 各 stage 的 sema/hir/interpreter 验收记录
- [ ] 后端目标契约：
  - [RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md](../docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md)：46 个语言级 opcode；
  - [RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md](../docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md)：`.jbc` v1/v2；
  - [JADEER_VM_V3_CALL_CENTRIC_CONTRACT_2026-12-26.md](../docs/JADEER_VM_V3_CALL_CENTRIC_CONTRACT_2026-12-26.md)：`.jbc` **v3**（只接受 v3；`JO_CALL_METHOD=0x4F`/`JO_CALL_SUPER=0x50`；emitter 调用发射改为 `CALL_METHOD`/`CALL_SUPER`，`LOAD_METHOD` 仅保留给方法值/spread/回退）；设计已冻结，待实现；
  - [JADEER_VM_RUNNER_CONTRACT.md](../docs/JADEER_VM_RUNNER_CONTRACT.md)；
  - [JADEER_JBC_TOOL_CONTRACT.md](../docs/JADEER_JBC_TOOL_CONTRACT.md)；
  - [JADEER_HOST_BUILTINS_CONTRACT.md](../docs/JADEER_HOST_BUILTINS_CONTRACT.md)。
- [ ] 建立一份“前端 → opcode/ABI 映射表”：每个 AST/HIR 构造应生成哪些 opcode、哪些常量、异常表/行表怎么填。

---

## 2. 项目脚手架

建议结构：

```text
S:\jadeer\compiler\
  src\
    main.jde
    lexer\
      token.jde
      lexer.jde
    ast\
      ast.jde
    parser\
      parser.jde
    sema\
      sema.jde
      types.jde
      symbols.jde
    hir\
      hir.jde
    diagnostics\
      diagnostics.jde
    bytecode\
      emitter.jde
      jbc_writer.jde
    builtins\
      builtin_ids.jde
  tests\
    lexer\
    parser\
    sema\
    hir\
    emitter\
    fixtures\
  fixtures\
  README.md
```

- [ ] `compiler/README.md`：构建/运行/测试命令、stage0 方式、范围。
- [ ] 测试目录约定：单元测试、oracle 对比、`.jbc` smoke。
- [ ] 固定一个简单的测试运行方式（先用 Rust `jadeer run compiler/src`）。

---

## 3. 里程碑 M0：Walking Skeleton（最先做）

目标：**一条最短路径跑通**，不追求语言完整。

- [ ] 前端能解析最小程序：

  ```jadeer
  func main() -> void:
      return
  ```

- [ ] 输出最小 `.jbc`：前端 emitter 直接构造模块，经 RN-J `bc.save_file` 写出；不再经过独立文本 IR/JSON 桥。
- [ ] 用 `jadeer-vm` 成功执行，exit 0；
- [ ] 用 `jadeer-jbc validate` / `dump` 确认模块内容；
- [ ] 加一个算术极小程序验证实际计算：
  - 例如 `func main() -> int: return 1 + 2`；
  - 再逐步支持 `print`（映射到 RN-J 的 stdout host builtin 或前端最小 std 包装）。
- [ ] 先建立“源码 → 前端 → `.jbc` → VM → 结果”的端到端测试脚本。

> 目标不是一次实现所有语法，而是尽早验证 **你的 emitter/VM 是通的**。

---

## 4. 里程碑 M1：Lexer

- [ ] UTF-8 源文件读取与文本缓冲；
- [ ] 行/列/byte offset → span；
- [ ] 注释 `#`、文档注释 `##`；
- [ ] 关键字、标识符、类型名；
- [ ] 数字：十进制、下划线、十六进制/二进制/八进制（按 Rust 参考实现）；
- [ ] 字符串：单/双/三引号、转义、插值（`prompt` 等先按 bootstrap 子集处理）；
- [ ] 运算符：`+ - * / // % ** & | ^ ~ << >> == != < <= > >= = += ... -> ...`；
- [ ] 标点：`:` `,` `.` `(` `)` `[` `]` `{` `}` `?` `*` `**`；
- [ ] 缩进/换行/块结构相关 token（与 Rust lexer 契约一致）；
- [ ] 针对每个 Token 的 span 写黄金测试；
- [ ] 用 Rust oracle 比对非法字符/非法数字/非法转义的诊断位置。

---

## 5. 里程碑 M2：AST 与 Parser

- [ ] AST 节点模型（表达式/语句/声明/模式/类型/注解/文档注释）；
- [ ] 顶层声明：
  - `func`、`var`、`const`、`class`、`enum`、`trait`、`interface`、`abstract class`、`import/from`；
- [ ] 类型语法：
  - 基本类型、`Array[T]`、`Tuple[...]`、`Dictionary[K,V]`、`Set[T]`、`Task[T]`、`T?`、`Callable`、`any`、泛型实参、函数类型（按 Rust 实际支持；不支持的先不做）；
- [ ] 语句：
  - `var/const`、赋值/复合赋值、表达式语句、`if/elif/else`、`while`、`for`、`break/continue/pass/return`、`raise`、`try/except/else/finally`、`with`、`match`；
- [ ] 表达式：
  - 字面量、变量/成员/下标/调用、一元/二元运算、条件表达式 `a if c else b`、容器字面量、类型测试 `is`/`as`、`await`；
- [ ] 参数：
  - 类型注解、默认值、`*args`、`**kwargs`、`out`、关键字实参、调用展开；
- [ ] 模式：
  - `match` 的字面量、枚举、捕获、通配、OR、`as`、序列、映射、类模式、rest、guard；
- [ ] 错误恢复：至少能在第一个语法错误后继续报告多个错误；
- [ ] 黄金测试：AST dump / 诊断集合与 Rust oracle 一致（可以先用简化 dump 比较）。

---

## 6. 里程碑 M3：Sema / 类型检查

从基础到高级分批：

### M3.1 必要基础

- [ ] 符号表：模块、类、函数、局部作用域、遮蔽；
- [ ] 类型表示：基础类型、可空、容器、泛型实例、函数类型/Callable、Task；
- [ ] 类型注解解析与解析结果绑定；
- [ ] `var/const`、赋值、运算符类型规则；
- [ ] 函数/方法/重载（如适用）/返回类型；
- [ ] 控制流与确定赋值 DA；
- [ ] 表达式类型检查；
- [ ] 类字段/方法/构造器；
- [ ] 可空性：`T?`、流敏感收窄、空访问诊断；
- [ ] `is`/`as` 类型测试和收窄；
- [ ] `any` 的动态面与限制；
- [ ] 容器类型规则、索引/迭代、可哈希检查；
- [ ] 内建函数 `print/len/assert/range`。

### M3.2 高级语义（bootstrap 子集尽快需要）

- [ ] `out` 参数 copy-out 静态规则；
- [ ] 默认参数/关键字实参/varargs/kwargs/调用展开；
- [ ] 泛型函数/类/方法、显式类型实参、上界、类型擦除；
- [ ] abstract class / trait / interface；
- [ ] 继承/覆写/虚分派/显式实现；
- [ ] 异常类层级、`raise`/`try/except/else/finally`/cause；
- [ ] `match` 穷尽性/可达性/绑定作用域；
- [ ] `with` 协议；
- [ ] `Callable` 引用来源/动态调用限制。

> 第一阶段无需实现 Stage 8B/8C-min；把它们留到 bootstrap 固定点之后。

### M3.3 诊断 parity

- [ ] 错误码/消息/span/排序/去重与 Rust oracle 一致；
- [ ] 警告（如 `TraitMemberShadowedByBase`）；
- [ ] 诊断格式化输出，兼容 VSCode 工具包的 `jadeer check` 期望格式（前/后端接入时）。

---

## 7. 里程碑 M4：HIR / 中间表示

- [ ] 确定是否需要完整 HIR，还是 AST → typed IR → bytecode；
- [ ] 规范化：名字解析、作用域、方法解析、泛型擦除、默认参数/varargs/out 脱糖、`with`/`match`/`try` lowering；
- [ ] 为每个表达式/语句保留源 span（行表生成用）；
- [ ] 内部 HIR/类型 IR 可转调试文本/结构（仅供调试/测试，不作为 `.jbc` 的外部发射桥）；
- [ ] Rust oracle 对照：HIR 级别 dump 可选，至少语义/行为对照。

---

## 8. 里程碑 M5：Bytecode Emitter 与 `.jbc`

对照 [RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md](../docs/RUNTIME_NATIVE_VM_LANGUAGE_CONTRACT.md)：

- [ ] 常量池：null/bool/float/int(BigInt)/String/容器/类/函数/模块等；
- [ ] 函数：arity、local_count、code、行表、异常表、home、variadic、super_target；
- [ ] 类/方法/接口/trait/静态字段/全局定义；
- [ ] 指令发射：
  - 常量/栈/局部/分支/循环；
  - 算术/比较/相等/逻辑；
  - `CALL`/`RET`、原生/字节码/`OBJ_METHOD`；
  - 容器 24 opcode、数值 10 opcode、对象/类 7、方法/全局/调用 5；
- [ ] `try/except/finally` 异常表、finally 路径；
- [ ] `match`/`with`/`out`/kwargs/varargs 的 lower 映射；
- [ ] 保留原 `source span → line` 行表；
- [ ] 写 `.jbc`：
  - 前端 emitter 直接构造模块，通过 RN-J Host Builtins `bc.save_file` 落盘；不再设计独立的 IR→`.jbc` 桥；
  - 核验 v1/v2、HOST builtin 引用（`HOST_BUILTIN`/`HOST_CLASS` 记录）；
- [ ] 用 `jadeer-jbc validate/dump` 检查每个 emitter 输出；
- [ ] 行为对照 Rust `jadeer run`：stdout/错误/退出码一致。

---

## 9. 里程碑 M6：VM 端到端测试集

- [ ] 建立 `.jde` fixture 语料：
  - 算术/位运算/比较；
  - 函数/递归/默认参数/varargs/out；
  - class/inheritance/virtual dispatch；
  - 容器/字符串；
  - 异常/try/finally；
  - match/with；
  - 泛型/abstract/trait/interface；
  - Callable；
  - 负例诊断。
- [ ] 每个 fixture 输出：
  - `jadeer check` Rust 诊断 oracle；
  - `jadeer run` Rust 运行结果 oracle；
  - 你的前端 → `.jbc`；
  - `jadeer-vm` 运行结果；
  - diff。
- [ ] 建立自动化脚本：一条命令跑全部前后端一致性测试。

---

## 10. 里程碑 M7：Bootstrap / Stage0

- [ ] 前端 emitter 直接生成 `.jbc`（不再设计独立文本 IR/JSON 发射桥）；
- [ ] 确定首个前端编译器 `.jbc` 的引导入口（stage0 引导产物）；获得后所有自举编译均在 native VM 上运行；
- [ ] 让前端编译自身源码 → Stage1 `.jbc`；
- [ ] 验证 Stage1 `.jbc` 可在 `jadeer-vm` 中运行；
- [ ] 再让 Stage1 编译自身 → Stage2，Stage2 → Stage3；
- [ ] 比较 Stage2 == Stage3 固定点；
- [x] 自举编译器运行所需的 RN-J Host Builtins 已由后端交付（直接使用，不新增桥）：
  - `fs.read_text`/`fs.write_text`/`fs.list_dir`；
  - `stdout`/`stderr`；
  - `argv`/`env`；
  - `time`；
  - `bc.save_file`；
- [ ] 明确 Stage0 结束后的切换：默认 `jadeerc` 改为自举版本，Rust 仅保留 oracle。

---

## 11. 里程碑 M8：Parity 与收尾

- [ ] 与 Rust Stage 1–8C-min 做完整语料差分：
  - 接受/拒绝；
  - 诊断码/消息/span/排序；
  - 运行结果/print/异常/退出码；
- [ ] 补齐 bootstrap 时未实现的：
  - async/await/Task；
  - signal/事件循环；
  - 8C-min prompt、@export、@tool；
- [ ] 标准库：
  - 用 Jadeer 包装 Host Builtins；
  - `std.fs`、`std.env`、`std.async`、容器方法等；
- [ ] 移除对 Rust 的默认依赖，保留 oracle 回归套件。

---

## 12. 自举完成后（Post-SelfHost）计划

> 原则：bootstrap 阶段以“Jadeer 程序能正常编译/运行”优先，允许浮点字面量解析在极端输入上与 Rust oracle 有细微差异；Stage2 == Stage3 固定点跑通后，再补下面这些严格 parity 项。

### 12.1 Binary64 十进制解析器（float literal）

**背景（现状）**

- [x] Lexer 已能识别十进制整数/小数/指数并计算常见 `float` 值；
- [x] 已将计算改为“单一有理数 + 一次 `int / int -> float` 除法”，消除常见的先除再乘二次舍入；
- [ ] **仍缺少严格的 IEEE 754 binary64 十进制解析**：超长十进制、halfway tie、次正规数（subnormal）、溢出/下溢边界的数值不保证与 Rust `f64::from_str` 逐位一致。

**目标**

- [ ] 实现与 Rust `f64::from_str`（等价的 IEEE 754 binary64 十进制转换）一致的解析：**正确舍入（round-to-nearest, ties-to-even）**；
- [ ] 输入：Lexer 已扫描并去掉下划线的十进制数字串/小数位数/指数（`e`/`E` 可带 `+`/`-`）；
- [ ] 输出：精确的 binary64 值，并正确处理：
  - [ ] 普通有限数；
  - [ ] 次正规数（subnormal）与最小正规数边界；
  - [ ] 上溢 → `+Infinity` / 下溢 → `+0.0`（与 oracle 一致）；
  - [ ] halfway ties（按 ties-to-even 舍入）；
  - [ ] 超长尾数、前导/尾随零、极大/极小指数；
  - [ ] 负号处理（若符号由 parser 处理，则接口保留正负值组合方式）。
- [ ] 不依赖“先转成宿主 double 再微调”，避免二次舍入；用任意精度整数/有理数完成十进制到二进制的精确转换与比较；
- [ ] 可以在纯 Jadeer 中实现（利用 runtime BigInt），也可以封装 native `strtod`/Rust 等价 helper，但必须统一接口并保证结果一致；
- [ ] 保留原始 lexeme（用于诊断与工具展示），解析结果写入 `TokenValue.Float` / 常量池；
- [ ] 自举完成后移除/停用 Lexer 当前的近似浮点计算路径。

**实现建议**

- [ ] 将十进制字面量精确表示为：
  - `mantissa`（去掉小数点和下划线的任意精度整数）；
  - `decimal_exp`（`指数 - 小数位数`），值 = `mantissa × 10^decimal_exp`。
- [ ] 通过精确整数比较确定最近的两个 binary64 候选值，按 ties-to-even 选择；
- [ ] 可先用 BigInt 实现十进制→二进制转换，再处理 subnormal 的缩放边界；
- [ ] 建立独立模块（例如 `frontend/float64`）与单元测试，不让 Lexer 本身膨胀；
- [ ] 若性能成为瓶颈，评估把解析放到 native runtime builtin，但保持 Jadeer 侧 API 不变。

**差分测试 / 验收**

- [ ] 与 Rust oracle `f64::from_str` 做逐位差分（bit-exact），而不是只比较打印文本；
- [ ] 固定边界语料至少包含：
  - [ ] `0.1`、`0.2`、`0.3`、`1.5`、`1e3`；
  - [ ] `5e-324`（最小次正规）、`2.2250738585072014e-308`（最小正规）；
  - [ ] `1.7976931348623157e308`（最大有限）、`1e308`、`1e309`（上溢）；
  - [ ] `1e-324`、`1e-400`（下溢）；
  - [ ] 构造的 halfway tie 附近多一位/少一位的十进制串；
  - [ ] 超过 1000 位的长尾数、大量前导零/尾随零；
- [ ] 随机生成/差分大量合法十进制浮点字符串，要求 0 mismatch；
- [ ] 集成测试：同一源码在不同阶段编译后，`.jbc` 常量池中的浮点值、运行时打印/比较/哈希结果一致；
- [ ] 完成标准：上述差分全部通过，Lexer 不再使用近似算法，编译器和自举产物在浮点字面量上达到 Rust oracle parity。

**优先级说明**

- 该任务**不阻塞自举**：当前常见浮点字面量已能正常编译运行；
- 放在 Stage2 == Stage3 固定点、自举编译器可用之后执行，作为 M8 Parity 的严格化子项。

---

## 建议先做的 10 件具体事情

1. 在 `compiler/` 下建 `lexer/parser/ast/sema/hir/bytecode` 骨架和 README。
2. 记录 bootstrap 子集：Stage 1–7B + 8A Callable。
3. 写 `func main() -> void: return` 的 walking skeleton：前端 → `.jbc` → `jadeer-vm`。
4. 在 emitter 中直接调用 RN-J Host Builtins（`fs`/`io`/`bc.save_file`）；不实现文本 IR/JSON 发射桥。
5. 实现 Token/AST 最小集和黄金测试。
6. 用 Rust `jadeer check` 诊断做 oracle 差分工具。
7. 实现表达式/变量/函数/返回/if/while 的 sema+emitter。
8. 跑通 `add`/递归/fib/class/异常 等 smoke。
9. 把你的前端源码自己编译成 `.jbc`，跑 Stage1。
10. 迭代到 Stage2 == Stage3 固定点，然后做 Stage 1–8C-min parity。

---

## 验收标准（自举前端真正完成）

- [ ] `compiler/src` 全由 `.jde` 写成，无 Rust 源码依赖；
- [ ] 能产出合法 `.jbc`，通过 `jadeer-jbc validate`；
- [ ] 能运行在 `jadeer-vm` 上；
- [ ] 能编译自身并得到 Stage1、Stage2、Stage3，且 Stage2 == Stage3；
- [ ] 完整 Stage 1–8C-min oracle 差分通过；
- [ ] 默认 `jadeerc` 可由自举版本提供，Rust 只作 oracle/fallback；
- [ ] bootstrap 期间未实现项与 stage0 引导入口约定有清晰文档和后续 TODO。

> 关键顺序：**先打通“小块语言 + .jbc + VM 运行”**，再扩大语言语义；不要在最初的 walking skeleton 之前就写完整 Stage 1–8C-min。
