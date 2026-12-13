# PatchIR-Next

用 LLVM IR C++ API 比较两份调用者声明为 O0 的模块，生成供人审阅的结构化补丁。支持文本 IR 和 bitcode 混用。没有变化时输出零字节，成功退出码为 0，参数错误、解析失败、验证失败和写入失败返回非零退出码。

## 构建与测试

已验证环境为 Linux x86-64、LLVM 和 clang++ 18.1.3、CMake 3.28.3、Ninja。需要提供 CMake 导入目标 LLVM 的共享库开发包。测试使用 Python 3、LLVM lit、同版本 clang 和 llvm-as。若发行版把 lit 放在别处，可给 CMake 传入 `-DLIT_SCRIPT=/path/to/lit.py`。只构建 CLI 可加 `-DBUILD_TESTING=OFF`。

在 PatchIR-Next 根目录执行以下命令。

```sh
source scripts/env.sh
cmake -S . -B build -G Ninja -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=Release -DLLVM_DIR="$(llvm-config --cmakedir)"
cmake --build build
ctest --test-dir build -V
```

`scripts/env.sh` 将临时目录放在 build/tmp。CTest 启动一套 lit 测试，详细日志显示各子测试的总数。单独运行性能测量可用 `python3 scripts/bench.py`。

## 用法

```sh
build/patchir diff \
  --before examples/constant/before.ll \
  --after examples/constant/after.ll \
  --output build/result.patchir \
  --opt-level O0 --context 3 --statistics
cat build/result.patchir
```

`--before` 和 `--after` 必填。省略 `--output` 或传入 `-` 写入标准输出。统计和诊断写入标准错误。输出文件不能与输入指向同一个文件。上下文默认 3 条指令，传入 0 只显示变化。统计中的 added 和 removed 按变动记录计数，多行指令算一条，修改同时计入两项。phis 统计两侧处理过的 PHI 总数。

`--opt-level` 默认 O0，仅接受 O0。工具依赖调用者声明，不自动判定实际优化级别。定义缺少 optnone 时给出警告。工具不运行任何优化 Pass。

```diff
diff --patchir

@@ function @calculate @@

@@ block %bb0 @@
- %v0 = add i32 %arg0, 10
+ %v0 = add i32 %arg0, 20
  %v1 = mul i32 %v0, 2
  ret i32 %v1
```

空格标记上下文，减号和加号分别标记旧记录与新记录。修改在同一位置连续展示旧、新两条记录。块内分离的上下文窗口重复显示块标题。函数签名、声明、链接和属性变动显示在函数标题下。模块级记录使用 `@@ module @@`，包含目标信息、源文件名、内联汇编、命名类型、COMDAT、全局变量、别名、IFunc 和命名元数据。忽略解析器产生的 ModuleID 和默认文件路径。属性组和元数据在相应记录内展开。此格式用于审阅，不能直接交给 llvm-as 或 patch 应用。

## 示例和项目结构

每个示例目录包含 before.ll、after.ll 和 result.patchir。`bash scripts/examples.sh` 会重新生成四份补丁。执行测试时会与仓库中的预期补丁逐字节比对。

| 目录 | 输入 | 预期变化 |
| --- | --- | --- |
| examples/constant | 变更 SSA 编号及加法常量 | 1 删 1 增 |
| examples/phi | 重命名两个前驱并交换 PHI 输入次序 | 空补丁 |
| examples/branch | 交换分支目标并改变 PHI 的一个值 | 2 删 2 增 |
| examples/clang-o0 | 真实 C 源码的 O0 IR | 1 删 1 增 |

可用下列命令按本机目标重新编译 C 示例。标准输入使两个版本有一致的源文件标识。

```sh
for side in before after; do
  clang -O0 -S -emit-llvm -x c - -o examples/clang-o0/$side.ll < examples/clang-o0/$side.c
done
```

- `include/Core` 定义双模块上下文和 New Pass Manager 接口。
- `src/CLI` 解析命令、读取验证输入并调度 Pass。
- `src/Matching` 处理函数、基本块和指令。
- `src/Analysis` 建立跨版本 Value 映射并规范 PHI 顺序。
- `src/Diff` 创建输出副本、处理属性与元数据并生成补丁。
- `tests/unit` 直接验证映射与输入不变性。`tests/integration` 由 lit 调用 `tests/cases.py`，覆盖 CLI 和端到端行为。

算法、限制和测试结果见 [设计与验证记录](docs/design.md)。
