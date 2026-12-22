# Batch 1 / t2 — nullable 流敏感收窄与 MissingReturn / 确定赋值 fixtures

本目录新增的 t2 fixtures（旧 42 个顶层 fixture 与 `containers_project`、`diagnostics_json/**` 未改动）。
诊断对齐口径见 `docs/JADEER_LANGUAGE_BATCH1_CONTRACT.md` §1.2/§2/§5。
新 fixtures 使用批次 1 语义，须由包含 t2 的新 stage1（自举 stage2/3）编译。

## 单文件

| 文件 | 模式 | 期望 |
|---|---|---|
| `batch1_t2_narrow_pos.jde` | run | 收窄正例；stdout 六行 `6 / 6 / 6 / 22 / 8 / 0` |
| `batch1_t2_narrow_neg.jde` | check | 10 条诊断（见文件头注释）：`UnassignedLocal`×3、`NullableAccess`×2、`InvalidOperator`（L1 非空与 null 比较）×1、`InvalidOperator`（L2）×4；不写 `.jbc` |
| `batch1_t2_missing_return_neg.jde` | check | 恰 4 条 `MissingReturn`（empty / branch / loop_true / inner）；其余函数不报；不写 `.jbc` |
| `batch1_t2_definite_assignment_neg.jde` | check | 恰 6 条 `UnassignedLocal`（5 条 `local '<name>' …` + 1 条复合赋值 `local is not definitely assigned`）；不写 `.jbc` |
| `batch1_t2_flow_pos.jde` | check | 0 诊断（双分支、早退、循环 break/continue、不可达代码、for 目标、嵌套分支） |
| `batch1_t2_flow_runtime_pos.jde` | run | **t13 / t6 F-1 回归**：循环前收窄 + 循环内复位（赋值/另一 nullable/continue/for target）+ 循环内 `print(x)`，含可变条件上限与 `String?`；stdout 为文件末 EXPECT（oracle 实测 186 字节，逐字节一致） |

## 项目模式（`--sema-root`）

| 目录 | 入口 | 期望 |
|---|---|---|
| `batch1_t2_project/` | `main.jde` | 正例；stdout `5 / 0 / 9 / 1 / 10`（跨模块 nullable 参数收窄、返回值、DA） |
| `batch1_t2_project_neg/` | `app/main.jde`（root = 该目录） | 负例；诊断归属 `lib.util`（`lib/util.jde`）：`MissingReturn`（helper）+ `UnassignedLocal`（unassigned）；不写 `.jbc` |

## 复现命令（新 stage1 经 `JADEER_STAGE1` 指定）

```powershell
$env:JADEER_STAGE1 = '<stage2.jbc>'   # 旧种子编译 compiler/src 得到的新编译器镜像
runtime-native\out\build\x64-Debug\jadeer.exe run compiler\fixtures\batch1_t2_narrow_pos.jde
runtime-native\out\build\x64-Debug\jadeer.exe check compiler\fixtures\batch1_t2_flow_pos.jde
runtime-native\out\build\x64-Debug\jadeer.exe check compiler\fixtures\batch1_t2_narrow_neg.jde --json
runtime-native\out\build\x64-Debug\jadeer.exe check compiler\fixtures\batch1_t2_missing_return_neg.jde --json
runtime-native\out\build\x64-Debug\jadeer.exe check compiler\fixtures\batch1_t2_definite_assignment_neg.jde --json
runtime-native\out\build\x64-Debug\jadeer.exe run compiler\fixtures\batch1_t2_project\main.jde --sema-root compiler\fixtures\batch1_t2_project
runtime-native\out\build\x64-Debug\jadeer.exe check compiler\fixtures\batch1_t2_project_neg\app\main.jde --sema-root compiler\fixtures\batch1_t2_project_neg --json
```

## 与 oracle 探针的关系

- `batch1_t2_narrow_neg.jde` / `batch1_t2_missing_return_neg.jde` / `batch1_t2_definite_assignment_neg.jde` 的 L1 诊断
  （`NullableAccess` / `UnassignedLocal` / `MissingReturn` / `InvalidOperator: cannot compare a non-nullable value with null`）
  与 `docs/probes/batch1/cases.json` 中同形探针的 code/message/span 一致；其余为 L2（只要求拒绝，native 沿用既有文案）。
- `nullable`（64）、`missing_return`（27）、`definite_assignment`（25）共 116 条 oracle 探针的重放结果见 t2 实现报告：
  115 条通过；`multi_print_container` 仅因 `print(Array/float)` 属 t4（§6.2）尚未实现而失败（其 sema 无诊断）。

## t2 自测摘要（2026-12-21）

- 旧种子 `build/selfhost/stage1.jbc` 编译最终 `compiler/src`：exit 0 / `ok=true` / 0 诊断；
  stage2 = 695,965 B，SHA-256 `1781D4799BEC771161F17F0D05BD547576CDDE3DEFA6F1D0CB14E8C8C70F489A`，`jadeer-jbc validate` 0。
- 以 stage2 编译 `compiler/src` 得 stage3：字节数与 SHA-256 与 stage2 完全相同（stage2 == stage3），validate 0。
- oracle 探针（nullable / missing_return / definite_assignment）经 native CLI + stage2：115/115 通过
  （L1 诊断 code/message/span 与 oracle 逐字段一致）；`multi_print_container` 待 t4。
- 旧 42 顶层 fixtures + `containers_project`：新旧 ok 状态一致，旧正例 `.jbc` SHA-256 全部不变，run stdout 一致。
- 随机差分（6 seeds × 80 个程序，flow 子集）：与 Rust oracle 的接受/拒绝及 L1 诊断 0 mismatch。
