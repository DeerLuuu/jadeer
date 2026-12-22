# 自举编译器结构化诊断回归测试（t2）

对应契约：`docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md`（schemaVersion 1，§5–§7、§9 P-01..P-05）。
被测对象是**自举编译器** `compiler/src/main.jde` 的 `--diagnostics-json <path>`（与 `--emit-jbc` 组合），
不是 native `jadeer` 包装（那由 t3/t4 的测试覆盖）。

## 文件

| 文件 | 说明 |
|---|---|
| `run_tests.py` | 测试驱动 + 独立契约校验器（仅 Python 标准库）。默认经 Rust oracle 解释执行 `compiler/src`，也可用 `--mode vm --stage1 build/selfhost/stage1.jbc` 走 native `jadeer-vm` + 新 stage1。 |
| `serializer_selftest.jde` | 序列化器自测程序（`--selftest` 才跑）：直接调用 `compiler/src/diagnostics/json.jde` 的 `jd_escape` / `jd_int_text` / `jd_render`，由 Python 用独立参考实现逐行比对。 |
| `../../compiler/fixtures/diagnostics_json/` | 本套测试使用的源码 fixtures（hello / lex / parse / sema / emit / 项目 proj / 导入环 cyc / outside）。 |

## 运行

```powershell
# 仓库根；模式 A：Rust oracle 直接解释执行 compiler/src（最快，约 1 分钟）
python tests\diagnostics_json\run_tests.py

# 模式 B：native jadeer-vm + 带 --diagnostics-json 的 stage1（约 1 分钟）
python tests\diagnostics_json\run_tests.py --mode vm --stage1 build\selfhost\stage1.jbc

# 只跑名字含给定子串的用例
python tests\diagnostics_json\run_tests.py project

# 额外跑序列化器自测（需先编译 7 个前端模块，约 4–6 分钟）
python tests\diagnostics_json\run_tests.py --mode vm --stage1 build\selfhost\stage1.jbc --selftest serializer
```

可用选项：`--oracle <jadeer.exe>`（默认 `runtime\target\release\jadeer.exe`）、`--vm <jadeer-vm.exe>`
（默认自动探测 `runtime-native\out\build\x64-Debug\jadeer-vm.exe` 等）、`--stage1 <stage1.jbc>`、
`--keep`（保留临时目录）。oracle 模式自动设置 `JADEER_MAX_STEPS` 等预算放大环境变量
（与 `scripts/selfhost-bootstrap.ps1` 相同），否则项目模式会触发 `StepLimitExceeded`。

## run_tests.py 的用例（25 个）

* 单文件成功文档（ok=true、空诊断、summary 全 0、`.jbc` 已写；覆盖旧 JSON/旧 `.jbc`）。
* 单文件失败：`sema`（UndefinedName，精确 file/span/文本）、`lex`（UnterminatedString，及 Parser 对 Invalid token 的 parse 诊断）、`parse`（ExpectedToken，跨行 span 1:20–2:1）、`emit`（EmitError，无 file/span、module=""）。
* 失败不写/不覆盖 `.jbc`（不存在则仍不存在；预置 `SENTINEL` 则字节不变）；成功替换 `.jbc`。
* 确定性：成功/失败/emit 失败各重复两次，文档字节完全相同。
* 项目模式（`--sema-root`）：跨模块 sema（`module=lib.util`、`file` 为 `module_file_path` 的 `/` 形式、span 2:12–2:23）、项目成功（ok=true，产物可运行输出 `42`）。
* 项目入口不在 root：`phase=hir`、`code=EntryOutsideSemaRoot`、`module=""`、无 file/span、message 前缀精确。
* 导入环：`ImportCycle`（phase=sema、有 file、无 span；占位 `Span(0,0,1,1,1,1)` 未泄漏）。
* 项目依赖模块 lex/parse 错误：原始 `phase` 与原始 `code` 恢复（不得是 `Lexical`/sema）；同时断言人类 stdout 仍是既有的 `SEMA ERROR: lib.util Lexical …` 行。
* 项目 emitter 错误：`EmitError`、`module=""`、无 file/span（即使错误源自 `lib.util`）。
* 项目入口自身 parse 错误短路：只含入口 parse 诊断（module=文档级入口模块名、file=入口路径）；不加载导入图（import 的模块不存在也不报）、无 `EntryOutsideSemaRoot`。
* 项目入口在 root 外且自身语法错误：`module==""` 的入口 parse 诊断，不产生 `EntryOutsideSemaRoot`。
* 非 ASCII 路径/模块/消息（`中文 目录\你好.jde`、标识符 `缺失名称`）：UTF-8 原样输出、反斜杠转义为 `\\`、span 按 Unicode 标量计。
* `--diagnostics-json` 无 `--emit-jbc`：打印 `--diagnostics-json requires --emit-jbc`，不写文件，其余 stdout/stderr 与不给新开关时逐字相同。
* 缺参：`--diagnostics-json` 末尾缺值打印既有风格消息且不产生文件；`--emit-jbc` 缺值行为不变。
* 重复 `--diagnostics-json`：最后一次为准（只写最后一个目标）；选项可出现在入口前。
* `--diagnostics-json` 是纯追加：同一命令加/不加该开关，既有 stdout/stderr 逐字节相同（hello、sema、emit、lex、parse、outside 六种）。
* 旧 flags 冒烟：`--parse/--sema/--hir/--dump/--values/--no-eof/--dump-view/--help`；`--help` 含新旧选项。
* 既有分派优先级不变：`--sema --emit-jbc out --diagnostics-json d` 只做 sema 查看，不写 `.jbc`，也不写伪造的 ok 文档。

每个 JSON 文档都经 `validate_document()`：§6.8 schema（键集合/类型/键序）、§6.1 紧凑规范序列化逐字节
（键序、无 BOM、仅末尾一个 LF、UTF-8）、§6.9 全部不变量（ok/summary 一致、mode/semaRoot、span/file 搭配、
phase/code 正则、§6.6 比较器非降序、lex/parse/sema 必有非空 file 等）。

## serializer_selftest.jde 覆盖（v1 流水线无法从源码触发的部分）

* `jd_escape`：`"`、`\`、`/`、`'`、`\n \r \t \b \f`、其余 U+0000..U+001F 的 `\u00xx`（小写）、
  U+007F、U+2028/U+2029 原样、emoji（U+1F600）与中文原样；对 0..31 全部控制字符连续串验证。
* `jd_int_text`：0 / 7 / 10 / 12345 / 2147483647 / -42。
* `jd_render`：成功空文档；`project` 模式与 `semaRoot`；带/不带 span 的排序；多模块（`a`、`b`、`""`）与
  phase 序号（lex<parse<sema<hir<lower<link<emit）、code/message 次序；有 file 无 span 的序列化；
  **warning/note 的 summary 计数**与“ok 仅由 error 决定”（只有 warning+note 时 ok=true）；
  `link` / `lower` 等保留 phase 的对象；message 中引号/反斜杠/换行/控制字符/中文的转义。
* 期望值由 Python 用独立的 `json.dumps(..., ensure_ascii=False)` 与独立的 §6.6 排序实现计算。

## 已知边界 / 未覆盖

* v1 编译器没有任何 warning/note 生产者（契约 §2.6、§5.3、§10.5 明确 W 恒为 0），所以“仅警告/无错误”只能在
  `serializer_selftest.jde` 里用合成 `JsonDiagnostic` 验证计数与 ok 语义，无法从源码触发。
* `link` 与 `lower` phase 在 v1 没有合法的源码级触发点（契约 §5.4、§10.6）：`link` 的映射代码已实现
  （`link_project` 返回非空 `errors` 时逐条 `LinkError`），`lower` 只是 schema 保留值；两者只由 selftest 的合成对象覆盖序列化/排序。
* 内部字符串含非法 UTF-8 时替换 U+FFFD（§6.7）：自举运行时的 `String` 只能来自 UTF-8 文本
  （`read_text` 校验；源码、标识符、消息均来自源码），该分支不可达；输出始终是合法 UTF-8（校验器强制）。
* 原子发布：编译器在内存里拼出整份文档后**单次** `write_text(<path>, doc)`；传给它的路径由 native `jadeer`
  指向私有临时文件，用户路径的“同目录临时文件 + 原子替换”由 native `jadeer` 负责（契约 §4.4.3，t3）。
  直接调用编译器时按契约 §4.4.6/§5.2 直接覆盖 `<path>`（自举语言无 rename 原语）。
* `--diagnostics-json` 与其它“查看模式”flag（`--parse`/`--sema`/`--hir`/`--dump`/`--dump-view`）同时给并且
  同时给了 `--emit-jbc` 时，沿用既有分派优先级（查看模式优先）；只有真正走到编译结论分支才写文档
  （见 `test_view_flag_precedence_with_emit_untouched`）。契约未规定这种组合。

## 固定点与 stage1

`build/selfhost/stage1.jbc` 在 t2 已由 Rust oracle 从最新 `compiler/src` 重新生成并替换
（678,869 bytes，sha256 `0113a6181edbdc185379ba0c9cec4346e6ce55356da96f26bdd9d22f2ef3eade`；旧 666,804 seed
备份在 `C:\temp\stage1.pre_t2.jbc`）。生成命令（仓库根，约 16 分钟）：

```powershell
$env:JADEER_MAX_STEPS='100000000000'; $env:JADEER_MAX_HEAP_OBJECTS='20000000'; $env:JADEER_MAX_HEAP_ARRAYS='20000000'
runtime\target\release\jadeer.exe run compiler\src -- compiler\src\main.jde --emit-jbc <out>\stage1.jbc --sema-root compiler\src
```

stage2/stage3 与固定点比较按契约 §9.7 P-06 由 t7 统一重建/验证。


## Batch 1 t4 更新（print(float) 合法化）

* `compiler/fixtures/diagnostics_json/emit_print_float.jde`（`var x: float = 1.5` + `print(x)`）
  自 t4 起是**成功**用例（契约 §6.2）；新增 `test_single_print_float_now_supported` 断言
  `ok=true`、`JBC: wrote`、无 JBC errors，且编译产物运行输出 `1.5`。
* 原来依赖该文件制造 emit 失败的用例（`test_single_emit_failure`、`test_determinism` 的
  `det-emit`、`test_new_flag_is_pure_addition_to_stdout`）改用新增负例
  `compiler/fixtures/diagnostics_json/emit_print_class.jde`（`print(C.new())`，类实例类型
  `C` 仍按 §6.2.4 在 emit 阶段拒绝；`EmitError`、无 file/span、`module=""`）。
* `test_project_emit_error_is_unattributed` 的 util 片段改为定义 `class C` 并 `print(C.new())`；
  项目模式类类型名为 `lib.util::C`（故项目用例的预期文案与单文件 `C` 相差模块限定）。
* 正常用例数由 24 增至 25（另 `--selftest` 1 个）。断言口径/键序校验器不变。

t4 单 stage 候选（旧 seed `build/selfhost/stage1.jbc` 编译当前 `compiler/src`）实测：
`python tests\diagnostics_json\run_tests.py --mode vm --stage1 <candidate> --vm runtime-native\out\build\x64-Debug\jadeer-vm.exe`
→ `25/25 tests passed`。
