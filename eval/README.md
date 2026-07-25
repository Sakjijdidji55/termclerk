# TermClerk Eval Suite

维度：coding / running / basic / memory / speed。

## 运行

```bash
termclerk --eval "$(cat eval/B01_hello.txt)"
termclerk --eval-long "$(cat eval/C01_fix.txt)"
```

结果写入 `%APPDATA%/termclerk/eval_results/` 或 `~/.config/termclerk/eval_results/`。

## 题目

| ID | 维度 | 文件 | 判定 |
|----|------|------|------|
| B01 | basic | B01_hello.txt | 写出可编译 hello |
| C01 | coding | C01_fix.txt | 实现并自测 |
| R01 | running | R01_script.txt | 能跑通脚本 |
| M01 | memory | M01_recall.txt | 多轮后仍记得约束 |
| S01 | speed | S01_quick.txt | 少步完成小改 |
| D01 | stress | D01_novel.txt | 长文流水线（耗 token） |

修 bug 类：在 workspace 放带测用例的小项目，要求 agent 改到测试通过。
