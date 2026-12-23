# t10 修复报告：项目模式 `is` 收窄丢失规范类名（stage1→stage2 自举 BLOCKER）

任务：t10（match-frontend-dev，repair）。契约：t7 三级固定点复现的 BLOCKER。
inScope：`compiler/src/sema/sema.jde`、`compiler/src/hir/lower.jde`、`compiler/fixtures/`、
`docs/probes/match_case/`、`docs/JADEER_MATCH_CASE_CONTRACT.md`。
**未修改** `runtime-native/`、`runtime/crates/`、`scripts/`、`build/selfhost/`（t7 专属）。

## 1. 现象与根因

- t7 用新 stage1（t8 候选，1,205,277 B / `DEE59985…CE005`）作为种子编译最终 `compiler/src/main.jde --sema-root compiler/src`
  时 **exit 4**，10 条 `emit[EmitError]: member expression not supported in minimal emitter`（旧种子→stage1 正常，
  stage1→stage2 失败）。全量 `stage2.json` 显示 10 条 emit 错误，无 sema 错误。
- 最小复现（t7 `%TEMP%\t7m-repro-is-narrow`）：
  `lib.jde` = `class Base: var x: int = 0` / `class Sub: extends Base: var y: int = 1`；
  `main.jde` = `from lib import Base, Sub` + `func f(b: Base) -> int: if b is Sub: return b.y; return b.x`。
  Rust oracle 接受并输出 `1`；t8 候选 Sema 通过（`ok=true` 前）但 emit 报 `member expression not supported`。
- 根因：t3 的 `x is T` 真分支流收窄在 `narrow_condition` 里用 `resolve_type(ise_n.ty)` 得到 `SemaType`
  （`name` 是源码声明名，如 `Sub` / `HirWildcardPattern`，**不是**项目模式规范名 `lib::Sub` / `hir.hir::HirWildcardPattern`）。
  `NameExpr` 读取时 `ne.read_type = type_name(nty)` 写回裸名；没有泛型的模块（`generic_erased == false`，如
  `hir.dump`）不会用 `expr.sema_type` 覆盖；`lower_name_expr` 直接把 `ne.read_type` 写进 `HirLocalExpr.type_name`；
  Lower 在项目模式用 `find_class(<module>::<Class>)` 查找失败 → 成员访问落入 `HirMemberExpr` → emitter 拒绝。
  `compiler/src/hir/dump.jde::dump_hir_pattern` 的 `if pat is HirClassPattern:` 后有 10 处 `pat.type_name` 命中此路径。

## 2. 修复点（仅 `compiler/src/sema/sema.jde`）

新增 `Sema.read_type_text(t: SemaType) -> String`，并把 `NameExpr` 收窄写回从
`ne.read_type = self.type_name(nty)` 改为 `ne.read_type = self.read_type_text(nty)`。

`read_type_text` 语义：

- **单文件模式（`module_name == ""`）**：直接 `return self.type_name(t)` —— 与原实现**逐字符相同**，
  单文件行为与旧 `.jbc` 字节不变。
- **项目模式**：Class / Interface / Enum → `match_entity_canonical(t)`（类/接口按 top_scope 实体符号的
  `module_name` 归一为 `module::Name`，别名导入 `from lib import Sub as S` 也按实体 `type.name` 归一到 `lib::Sub`；
  枚举有 t8 的 `enum_identity` 捷径）；保留 nullable 后缀；泛型实参擦除（与 Lower 规范类名一致）。
  容器 `Array[...]` / `Set[...]` / `Task[...]` / `Dictionary[K, V]` / `Tuple[a, b, ...]` 递归规范化
  （与 `type_text` 在项目模式下的词汇一致，仍保留 nullable `?`）。
  其余（`int`/`float`/`String`/`bool`/`void`/`null`/`any`/`TypeParam T`/`Function`/错误占位等）回退
  `self.type_name(t)`，与原来完全一致（不会把 `T` 改成 `any`）。
- 影响范围：`read_type` 只有 `Sema` 的 `NameExpr` 读取处写回、`Lower.lower_name_expr` 与 `erase_stmt_tree` 读取；
  属于 Sema 已收窄事实的文本表示，不改变收窄规则本身（`is T` 真分支 / `T? != null` 的判定不变）。

`compiler/src/hir/lower.jde` **未改**：`lower_name_expr` 照旧使用 `ne.read_type`，只是它现在已是项目模式规范名。
注意 `!= null` 的 nullable 收窄（`flow_inner_type(sym.type)`）同样得到规范化文本，因此 `var b: Base? = ...
if b != null: return b.x` 也一并修复（见 fixture 的 `h`）。

## 3. 新增回归 fixture / 测试

| 文件 | 说明 |
|---|---|
| `compiler/fixtures/is_narrow_project/lib.jde` | `Base`（`x`）/`Sub extends Base`（`y`）/`Box`（`item: Base?`） |
| `compiler/fixtures/is_narrow_project/main.jde` | `from lib import Base, Sub, Box` + `from lib import Sub as S`：`f`（`if b is Sub: return b.y`）、`g`（别名 `S` 收窄）、`h`（`Base?` 经 `!= null` 收窄后 `b.x`）；5 行输出 `1 0 1 0 0` |
| `compiler/fixtures/is_narrow_single.jde` | 单文件同形程序（`is` 收窄，无模块）：输出 `1 0`（应为与 oracle 一致且旧行为不变） |
| `compiler/fixtures/is_narrow_t10_run_tests.py` | 回归脚本：项目 fixture oracle-run 对比（stdout/exit）、`check --json` 0 诊断 ok=true、`build` + `jadeer-jbc validate`、单文件 oracle 对比、项目/单文件公共函数输出一致 |
| `compiler/fixtures/gen_t3_legacy_regression.py` | `NEW_PREFIXES` 追加 `is_narrow_`（新 fixture 不被当作“旧 fixture”与旧种子比较） |

新增文件均带 `is_narrow_` 前缀；`is_narrow_project/` 是项目目录、`is_narrow_single.jde` 是单文件，两者都通过前缀被
legacy regression 排除（旧 fixture 计数仍为 **124**：116 top-level + 8 project dirs）。

## 4. 命令与证据（2026-12-23，本机实测）

工具链：t7 的 fresh Release 构建 `%TEMP%\jadeer-match-t7-release-build\jadeer.exe`
（`JADEER_SOURCE_ROOT=S:\jadeer`，`JADEER_STAGE1=候选`；旧种子 = `build\selfhost\stage1.jbc` 1,101,498 B
CC5973CF…BB1941，未动）。

```powershell
# (1) 旧种子 build 当前 compiler/src → t10 单 stage 候选（bootstrap-safe；约 69 s）
$env:JADEER_STAGE1 = (Resolve-Path 'build\selfhost\stage1.jbc').Path
<release>\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
    -o C:\temp\t10-stage1.jbc --diagnostics-json C:\temp\t10-stage1.json
# exit 0；built C:\temp\t10-stage1.jbc；1,206,895 B
# SHA-256 4FDD979A0DEA958DF4D6C5E4AF236E29B126902A96E32C391ABCBAD7A1E2CA8A（validate 0）

# (2) stage1 → stage2 → stage3（修复后自举恢复；stage1 自身已与 stage2 相同）
$env:JADEER_STAGE1 = 'C:\temp\t10-stage1.jbc'
<release>\jadeer.exe build compiler\src\main.jde --sema-root compiler\src -o C:\temp\t10-stage2.jbc
# exit 0（68.6 s）；1,206,895 B；SHA 4FDD979A…1E2CA8A；validate 0
$env:JADEER_STAGE1 = 'C:\temp\t10-stage2.jbc'
<release>\jadeer.exe build compiler\src\main.jde --sema-root compiler\src -o C:\temp\t10-stage3.jbc
# exit 0（69.4 s）；1,206,895 B；SHA 4FDD979A…1E2CA8A；== stage2 逐字节；validate 0
# 即 stage1 == stage2 == stage3（固定点），无 EmitError

# (3) 最小项目 repro（t7 %TEMP%\t7m-repro-is-narrow）
$env:JADEER_STAGE1 = 'C:\temp\t10-stage1.jbc'
<release>\jadeer.exe check "$env:TEMP\t7m-repro-is-narrow\main.jde" --sema-root "$env:TEMP\t7m-repro-is-narrow" --json
# exit 0；{"ok":true,...,"diagnostics":[]}
<release>\jadeer.exe run ... ;  # stdout "1" == oracle `runtime\target\release\jadeer.exe run <dir>` stdout "1"
# 修复前（t8 候选 DEE59985…）：check exit 4，emit EmitError member expression not supported in minimal emitter
# 修复后：0 诊断；run exit 0，stdout 1

# (4) 新回归脚本（项目 + 单文件）
python compiler\fixtures\is_narrow_t10_run_tests.py --native <release>\jadeer.exe `
    --stage1 C:\temp\t10-stage1.jbc --jbc <release>\jadeer-jbc.exe `
    --oracle runtime\target\release\jadeer.exe --verbose
# 5 selected, 5 passed, 0 failed：
#   is_narrow_project run - oracle parity（stdout 1 0 1 0 0）
#   is_narrow_project check --json clean
#   is_narrow_project build + validate
#   is_narrow_single.jde run - oracle parity（stdout 1 0）
#   project vs single-file output consistency

# (5) 契约 Verify
runtime\target\release\jadeer.exe check compiler\src            # exit 0
runtime\target\release\jadeer.exe run compiler\src -- compiler\fixtures\jbc_phase2_ops.jde `
    --emit-jbc C:\temp\jadeer_match_frontend_smoke.jbc
# exit 0；SEMA: diagnostics 0；JBC: wrote ... bytes 6786 functions 6 classes 4

# (6) oracle 探针 / native 对拍（本轮 t7 又加了 2 条 info 探针 → 270 条）
python docs\probes\match_case\run_probes.py            # oracle probes: 270 run, 270 passed, 0 failed
python docs\probes\match_case\gen_cases.py --check     # measure check: 270 cases, 0 differ
python docs\probes\match_case\compare_native.py --native <release>\jadeer.exe --stage1 C:\temp\t10-stage1.jbc
# native compare: 260 selected, 260 passed, 0 failed (match)
python docs\probes\match_case\compare_native.py ... --native-class reject_ok
# native compare: 2 selected, 2 passed, 0 failed → match+reject_ok = 262/262

# (7) fixtures 与旧回归
python compiler\fixtures\match_t2_run_tests.py --native <release>\jadeer.exe --stage1 C:\temp\t10-stage1.jbc --strict-emit
# match t2 fixtures: 76 selected, 76 passed, 0 failed
python compiler\fixtures\match_t3_run_tests.py --native <release>\jadeer.exe --stage1 C:\temp\t10-stage1.jbc --jbc <release>\jadeer-jbc.exe
# match t3 fixtures: 12 selected, 12 passed, 0 failed
python compiler\fixtures\gen_t3_legacy_regression.py --native <release>\jadeer.exe `
    --old-seed build\selfhost\stage1.jbc --candidate C:\temp\t10-stage1.jbc --jbc <release>\jadeer-jbc.exe
# legacy regression: 124 fixtures (116 top-level, 8 project dirs), 124 passed, 0 failed
# （旧 .jbc 逐字节相同 / 旧诊断 JSON / 旧 run 输出；单文件读窄文本未变）
python docs\probes\call_syntax\compare_native.py ...     # 263 selected, 263 passed
python docs\probes\generics_abstract\compare_native.py ... # 255 selected, 255 passed
python docs\probes\exceptions\compare_native.py ...      # 199 cases, 199 passed

# (8) native ctest 22/22（独占运行；本机 PATH 无 ctest.exe，直接运行 fresh Release
#     CTestTestfile.cmake 的 22 条 add_test 命令，全部 exit 0）
# direct-ctest: 22 selected, 22 passed, 0 failed（含 test_is_tag）
```

## 5. 结论

- 最小项目 repro、别名导入收窄、nullable `!= null` 收窄均与 oracle 一致（`is_narrow_project`）。
- 单文件输出与 oracle 一致；单文件模式 `read_type_text` 直接返回 `type_name(t)`，旧 `.jbc` 字节回归 124/124 不变。
- 新 stage1 == stage2 == stage3：1,206,895 B / SHA-256
  `4FDD979A0DEA958DF4D6C5E4AF236E29B126902A96E32C391ABCBAD7A1E2CA8A`，validate 0。
  t7 可直接用 `C:\temp\t10-stage1.jbc`（或重跑同源构建）继续三级固定点与文档 errata。
- oracle 270/270、compare_native match+reject_ok 262/262、match_t2 76/76、match_t3 12/12、
  legacy 124/124、ctest 22/22、旧批次 call 263/263 / gen 255/255 / exc 199/199 全无回归；oracle `check compiler\src` exit 0。
