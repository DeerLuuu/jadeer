# async_t1_tests — async v1 编译器前端/字节码定向夹具（t2）

本目录是 t2 交付的 **编译器层** 门禁；只做 `jadeer check` / `jadeer build` +
对 `.jbc` 的静态形状断言，不执行 async 字节码（事件循环 / host builtins 由 t3/t4 落地）。

## 运行

```powershell
# 仓库根；stage1 默认 build/selfhost/stage1.jbc（或 JADEER_STAGE1 / --stage1）
python compiler/fixtures/async_t1_tests/run_async_tests.py

# 用 t2 候选镜像，并抽样对比“旧编译器 vs 新编译器”对旧同步夹具的 .jbc 字节
python compiler/fixtures/async_t1_tests/run_async_tests.py `
    --stage1 build/async-t2-stage1.jbc `
    --baseline-stage1 build/async-t2-stage0.jbc
```

`--only <substr>` 只跑名字含子串的夹具（如 `--only neg_await`）。

## 夹具分组

| 夹具 | 覆盖 |
|---|---|
| `pos_imports_and_aliases.jde` | from std.async import + `as` 别名（C-ASY-01） |
| `pos_coroutine_basic.jde` | 隐式协程、调用类型 `Task[R]`、前向调用、void await、重复 await（C-ASY-02/03） |
| `pos_await_expressions.jde` | await 优先级与结果类型在实参/容器/条件/一元/二元位置、`await await`（C-ASY-03） |
| `pos_std_async_types.jde` | sleep/yield_now → `Task[void]`、nullable/数组/any/相等、Callable 引用（C-ASY-02/12） |
| `pos_async_contracts.jde` | abstract/interface 合法 async、覆写一致、trait 复制、super/static 协程（C-ASY-07/08） |
| `pos_generic_coroutine.jde` | 泛型函数/泛型类方法的协程性经 subst/擦除保留 |
| `pos_async_placement_skips.jde` | `_init` / 默认值上下文不把声明变成协程（C-ASY-06 的“不触发”面） |
| `pos_bytecode_shape.jde` | wrapper/body 形状（C-ASY-13；runner 做二进制级断言） |
| `pos_spawn_shape.jde` | t8 回归：spawn 必为 `LOAD_CONST async.try_start; LOAD_LOCAL arg; CALL 1; JUMP_IF_TRUE`（callee 先压栈，不能是 `[arg][try_start][CALL 1]`） |
| `project_async/` | 项目模式跨模块协程 + 接口协程（`--sema-root`） |
| `neg_task_discarded.jde` | `TaskDiscarded`（C-ASY-04） |
| `neg_await_target.jde` | `InvalidAwaitTarget`（含 `await sig`）、`NullableAccess`（C-ASY-05） |
| `neg_await_placement.jde` | `InvalidAwaitPlacement` 全位置集合 + “不成为协程”的调用类型断言（C-ASY-06） |
| `neg_async_modifier.jde` | `AsyncModifierNotAllowed` + 合法抽象/接口 async 不报（C-ASY-07） |
| `neg_override_mismatch.jde` | `OverrideCoroutineMismatch`（类覆写 / 抽象实现 / 接口双向）（C-ASY-08） |
| `neg_coroutine_out.jde` | `CoroutineOutParameter`；同步 out 调用合法（C-ASY-09） |
| `neg_coroutine_variadic.jde` | `CoroutineVariadicUnsupported`；同步变参仍合法（C-ASY-10） |
| `neg_spawn_generic_args.jde` | spawn 泛型实参/参数类型/个数/关键字/spread/out（C-ASY-11） |
| `neg_imports_unresolved.jde` | `UnresolvedImportName`（std.async 表外名字） |
| `neg_import_module.jde` | `import std.async` → 既有 `UnsupportedSemanticFeature(StdNamespace)` |
| `neg_callable_await.jde` | `Callable` 动态调用结果 any → `InvalidAwaitTarget`（C-ASY-12） |
| `neg_trait_override_mismatch.jde` | 类自身方法覆盖 trait 协程方法 / 反向 → `OverrideCoroutineMismatch`；未覆盖的使用类正常复制协程性 |
| `neg_task_existing_rules.jde` | Task 既有规则：不可作条件/不可哈希/无成员；`is/as Task[...]` 保持显式 `InvalidTypeTest`（v1 限制，不静默错编） |

负例断言的是 **精确的 (code, startLine) 多重集**；任何新增/消失/换行都会让门禁失败，
以便审核时明确看到诊断面的变化。诊断 JSON 的两次运行逐字节相等（C-ASY-15）。

## 字节码形状断言（runner 内置只读 .jbc v3 解析器）

* 模块函数表恰好是可见名（`co` / `Box._init` / `Box.get` / `Box.sm` / `UsesTr.tm` / `main`），无 `$async`；
* 每个协程 wrapper：`params` 与原声明一致、`locals == params`、`ex_count == 0`，字节码恰为
  `LOAD_CONST builtin; LOAD_CONST body; LOAD_LOCAL 0..A-1; CALL A+1; RET`，常量 0 是
  host builtin `async.new_task`，常量 1 是 body 函数句柄；
* 每个合成 `$async` body 位于追加的池记录（不在模块函数表内），与 wrapper 同 arity，
  含 `JO_AWAIT 0`，只被 wrapper 常量引用；
* 非协程 `Box._init` 无 wrapper、无 `$async` 兄弟函数。
* **spawn 调用顺序（t8）**：`main$async` 中 `async.try_start` 的 `LOAD_CONST` 之后必须紧跟实参指令再 `CALL 1`
  （不得出现 `LOAD_CONST try_start` 紧邻 `CALL 1` 的旧顺序）；`pos_spawn_shape.jde` 上精确断言
  `LOAD_CONST try_start; LOAD_LOCAL t; CALL 1; JUMP_IF_TRUE`（实参为局部变量的最小形状）。

`J_FN_FF_MAY_SUSPEND` 是 `j_vm_validate` 运行期由 `JO_AWAIT` 推导的 `frame_flags`
（不入 .jbc 记录）；该验证由 `test_suspend.exe` 的 n05 校验器用例覆盖。

## 限制

* 运行 async 字节码需要 t3/t4 的 host builtins 149..152 与事件循环；当前 runtime 仍为
  148 builtins，因此 `jadeer-jbc validate` 对含 `async.*` 的镜像会按既有规则报缺 builtin。
  本门禁不断言运行时行为，见契约 §10.2/10.4（t5）。
* 断言依赖 `.jbc v3` 的记录布局（docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md §3/§4）。
