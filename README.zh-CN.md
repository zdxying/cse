# CSE — 一个小型 C++ 公共子表达式消除优化器

[English](README.md) | [中文](README.zh-CN.md)

CSE 分析你用 `//@cse` 标记的函数，找出跨语句重复的计算，并把去重后的区域写回。
它是独立的 C++17 工具，采用受 LLVM 启发的四段流水线 **前端 → IR → Pass → 后端**，
以「核心库 + FreeLB 插件库 + 两个可执行文件」的形式交付。

```cpp
//@cse
double compute(double a, double b, double c, double d, double e) {
    double t1 = a * b * c * d * e;
    double t2 = b * c * d;
    double t3 = c * d;
    double t4 = a * b;
    return t1 + t2 + t3 + t4;
}
```

## 特性

- **基于 DAG IR 的跨语句 CSE**：IR 构建阶段对表达式做哈希去重，再由专门的 pass
  提取分散在不同赋值语句中的公共子表达式。
- **计数循环展开**：`for (i = 0; i < N; ++i)` 展开为逐条语句，这是对循环体做任何
  跨语句优化的前提。
- **安全默认、按需放开**：`CSEConfig` 默认保守——不假设交换律、不做重结合、
  不假设无别名、未知调用一律视为有副作用；`cse` 命令行以 FreeLB 配置（代数规则
  开启）启动，加 `-s` 切到 FreeLB 的保守档，加 `--generic` 则使用完全不含 FreeLB
  钩子的通用 C++ 配置。
- **项目逻辑走钩子，不进核心**：`src/` 不含任何 FreeLB 知识，格子相关的全部行为
  通过 `CSEConfig` 钩子注入到 `plugins/freelb/`。
- **可度量的输出**：`-c` 报告优化前后的 FLOP 数，`--json` 以机器可读格式输出，
  `make test` 把这些数字固定为回归表。

## 流水线

```
[LoopTargetLocalize] → LoopUnroll → [Resolve] → ConstantFold → AlgebraicSimplify
  → [PostAlgebra] → [ReadMaterialize] → [Reassociate] → LICM → CSEPass
  → [ExprRecombine → AlgebraicSimplify] → ValueProp → DCE → Cleanup
```

方括号中的 pass 可选或受配置门控。插件通过 `PipelineBuilder` 在具名阶段
（`AfterUnroll`、`AfterAlgebra` 等）注入；各 pass 的说明、阶段表与完整的安全模型见
[docs/architecture.md](docs/architecture.md)。

## 环境要求

- GNU make
- 支持 C++17 的编译器（默认 `g++`，可用 `CXX=...` 覆盖）
- Python 3（`make test` 依赖它：孪生 harness、生成式模糊与若干检查脚本都是 Python，
  缺少它整套测试跑不起来；latset 防漂移与 FreeLB 校验另外还需要 FreeLB checkout）

## 构建

```bash
make            # 生成 bin/cse、bin/csegen、bin/libcse.a、bin/libcse.so、bin/libcse_freelb.a
make test       # 构建并运行完整回归
make release    # 清理后以 -O2 重新构建
make install PREFIX=/usr/local DESTDIR=  # 可执行文件、核心库、include/cse、cse-config、cse.pc
make clean
```

`libcse.a`/`libcse.so` 只含 `src/` 对象；FreeLB 插件单独归档为
`libcse_freelb.a`，由两个可执行文件静态链接。`make install` 安装核心库与
`$(PREFIX)/include/cse` 头文件；插件库与插件头文件保留在构建层。

### 嵌入核心库

`make install` 还会安装公共 umbrella 头、`cse-config` 与
`lib/pkgconfig/cse.pc`。第三方自定义 pass 不需要插件库，直接经核心 driver 运行：

```cpp
#include "cse.h"

#include <memory>
#include <string>

class TouchPass : public cse::Pass {
 public:
  std::string name() const override { return "Touch"; }
  void run(cse::IRModule&) override {}
};

int main() {
  cse::CSEConfig config;
  cse::driver::OptimizeOptions options;
  options.config = config;
  options.stagePasses.push_back(
      {cse::PipelineStage::BeforeEmit,
       [] { return std::make_unique<TouchPass>(); }});
  auto result = cse::driver::optimizeRegion(
      "double f(double a, double b) { return a * b + a * b; }", options);
  return result.outcome == cse::driver::RegionOutcome::Optimized ? 0 : 1;
}
```

```bash
c++ -std=c++17 $(cse-config --cflags) app.cpp $(cse-config --libs)
# 链接默认选 libcse.so；安装前缀不在系统库路径时，运行时补上：
LD_LIBRARY_PATH="$(cse-config --prefix)/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" ./a.out
```

## 用法

### 分析并优化 `//@cse` 区域

```bash
./bin/cse input.cpp -c          # 报告优化前后的 FLOP 代价
./bin/cse input.cpp             # 优化并写出 input.cpp.cse
./bin/cse input.cpp -r -v       # 启用表达式重组，并打印每个 pass
./bin/cse input.cpp -s -c --json
```

区域从首个 token 为 `//@cse` 的那一行开始（允许行首缩进，也允许 `//` 与 `@cse`
之间有空白），到下一个配平的 `{ ... }` 体结束；若标记的是声明，则到下一个顶层
`;` 结束。区域之外的内容原样保留。找到至少一个标记时，输出写到源文件旁的 `<input>.cse`；
没有标记或输入/输出文件打不开时不写文件，退出码为 1。其余退出码：0 全部区域可读，
2 部分区域读不了（原样透传），3 全部区域读不了，4 内部不变量或 `--verify` 失败。

| 选项 | 作用 |
|------|------|
| `-c`, `--cost` | 打印优化前后的 FLOP / 向量操作 / 访存 / 节点 / 语句计数（含覆盖率） |
| `--json` | 以 JSON 输出代价报告（配合 `-c`） |
| `-r`, `--recombine` | 启用提取公因子（`a*x + a*y → a*(x+y)`） |
| `-s`, `--safe` | FreeLB 配置的保守档（关闭不安全代数规则） |
| `--generic` | 通用 C++ 配置：纯 `CSEConfig`，不含 FreeLB token 过滤、向量钩子或 lattice pass |
| `-v`, `--verbose` | 逐 pass 打印到 stderr |
| `--dump-ir` | 打印每个 pass 前后的 IR（到 stdout） |
| `--verify` | 检查 pass 不变量（效果保持）；违规时退出码 4 |
| `--lattice NAME` | 仅 FreeLB 配置：用于解析 `LatSet::{q,d,cs2,...}` 并供代价模型使用的 lattice 集合（D2Q5、D2Q9、D3Q7、D3Q15、D3Q19、D3Q27） |
| `-h`, `--help` | 用法 |

### 生成 FreeLB 的 `.ur.h` 特化

```bash
./bin/csegen tests/csegen/moment.h /tmp/moment.ur.h
./bin/csegen --cost --lattice D3Q19 tests/csegen/moment.h /tmp/moment.ur.h
```

`csegen <input.h> <output.h>` 读取带 `// @cse` 标记的生产头文件，为每个受支持的格子集
（D2Q5、D2Q9、D3Q7、D3Q15、D3Q19、D3Q27）发射完全展开的特化。输入文件的 basename
必须是 `moment.h`、`equilibrium.h` 或 `force.h` 之一。未知 `--lattice`、区域内含
namespace/using 或未建模顶层构造、以及不会发射任何特化的运行都是错误：退出 1 且
不写输出文件。

`--cost` 报告与生成同一管线测得的优化前后 FLOP（`--json` 机器可读，
`--lattice NAME` 可重复以限定格子集）。FreeLB 的 `make cost` 用的就是它，因此报告的
成本始终与生成的 `.ur.h` 一致；通用的 `cse -c` 不施加生成器按结构体形状做的向量降级，
两者不可混用。每次成功运行还会向 stderr 打印覆盖率报告
（区域数 / 结构体数 / 发射与跳过数 / 特化总数；总数等于实际发射文本），生成器无法
处理的结构体会显式可见而不是被悄悄丢掉：
`csegen: coverage: 7 regions, 7 structs (7 emitted, 0 skipped), 42 specializations`。

FreeLB 通过 `third_party/cse` submodule 使用本工具：集成方式、构建入口与当前状态见
[docs/freelb_port_status.md](docs/freelb_port_status.md)。

## 安全模型

在保守模式下（`-s`，也是 `CSEConfig` 的默认值），优化通过八条机制保证行为等价：

1. **纯度**：调用默认视为有副作用，只有登记为纯的调用才允许去重或跨语句提取；
   任何"把两处出现折叠为一处"的重写都要求被折叠的子表达式是纯的。
   内建数学函数白名单只匹配**限定名**的自由调用（`std::sqrt`）：裸名 `max`/`min`/`abs`
   可能解析到用户自己的函数，合并两次调用会丢掉副作用；成员调用（`obj.sin`）同样不查白名单。
2. **内存**：只有只读根的 load 可共享；可变/未知根的 load 每次独立，避免跨 store 复用。
   **指针与引用形参（`T*`、`T&`、数组）一律不视为只读根**——`const` 只承诺"不通过它写"，
   不承诺没有别的名字指向同一对象（`f(x, x)` 可把 `const T&` 与 `T&` 绑到同一实参）；
   显式打开 `noAlias` 才恢复共享（FreeLB profile 已打开：其 kernel 的实参从不互为别名）。
3. **赋值可见性**：变量按名字驻留，重新赋值不产生新节点，同名子表达式仍是**同一个节点**。
   因此跨语句改写必须检查写操作：CSE 只在"定义点到每个使用点之间都没有写入其操作数"时
   才提取；值传播只内联"初值依赖的变量在整个函数内都没被写过"的定义。元素/成员写
   （`a[i] = v`、`p->f = v`）算作对 lvalue **根**的写——可能有别的指针指向同一对象，
   这是保守答案。
4. **支配**：位于 `if`/`else`/循环内的表达式标记为 nested，绝不外提。顶层 `if` 的
   整个条件也属于守卫上下文：`if (p && (10/k))` 中的 `10/k` 不得被单独提出。
5. **可投机性**：`isSpeculatable`（`analysis/purity.h`）回答的是另一个问题——
   *这个求值能不能放到源码不会执行它的位置？* 它与"能否重复求值"只在陷阱处分歧：
   `1/k` 可以重复求值（值相同）但不可投机（`k=0` 时 trap）。它保证
   `k ? 1/k : 0` 不会在 `k = 0` 时求值那个除法。
   守卫操作数（三元的两臂、`&&`/`||` 的右操作数）只有在可投机时才提取；
   提取**整个**条件表达式始终安全（它保留内部短路），所以只需检查条件/左操作数。
6. **作用域**：遮蔽变量做 alpha-rename，同名但无关的声明不会被误合并。
   当 region **读取**一个它从未声明的名字时（`double s = t;` 而 `t` 是全局），
   后续的 `double t = a;` 也必须改名，否则两者会成为同一个节点。
   所有生成名（`__s`、`__u`、`_cse_`、`_licm_`）都来自 `IRModule::freshName`；
   构建前还会 reserve 函数中出现的全部标识符，因此稍后才读到的外部名也不会撞节点。
7. **展开前提**：只有当循环体声明的每个局部变量都能被内联或安全改名、循环变量未被循环体内的
   `++`/`--` 改写、**循环变量不在循环语句之外被读**、且循环体不含属于本循环的
   `break`/`continue` 时才展开，否则保留循环。循环变量还须在 `for` 初始化子句中声明
   （初始化子句为赋值时也不展开），且声明类型必须是基本标量或标准无符号 typedef；
   替换常量携带该类型（`(double)2`、`(unsigned int)0`、`(size_t)0`）。unsigned 计数器
   与负常量比较、`bool`/`char`、项目自定义 typedef 时保留循环。
8. **递归有界**：表达式与语句解析深度上限 512 层（一元链、赋值链、嵌套块、无花括号 if
   都计数），超限报 `CSE-PARSE-DEPTH` 并把区域原样透传，而不是栈溢出崩溃。

代码生成还会**原样打印它拿到的树**：同优先级的右子节点一律保留括号——IEEE-754 下不仅
`a - (b - c)`、`a / (b * c)` 不等于去括号的形式，连 `a * (b * c)` 与 `(a * b) * c`
的舍入也不同。

代数规则按授权类型分开：交换律/结合律用 `assumeNumericCommutative` /
`assumeNumericAssociative`，浮点重排（加法重结合、乘法链重排）用 `allowFpReassoc`，
特殊值/符号零恒等（`x*0`、`x-x`、`0/x`、`x/x`、`x+0`、`0-x`）用 `allowUnsafeFpIdentities`。

零恒等式替换的是**整个表达式**，所以替换出的常量必须携带表达式的 int/float 类型：
源码算的是 double，却发射整型 `0`，会把外层 `/ 4` 变成整除。load 的类型无法证明，
因此由 `assumeFloatOperands`（FreeLB profile 开启，`-s` 关闭）声明"无法证明的操作数
按浮点处理"，这正是 `0 * cell[i]` 得以折叠的原因。**可证明的整型始终优先**，
所以 `(0 * k + 2) / 4` 仍然是整数除法。

有一条规则无条件开启，因为它逐位精确：符号规范化（`a * (-b) -> -(a * b)`）。
它唯一的偏差是 `0 * inf` 产生的 **NaN 符号位**——那不是 IEEE-754 的可观察值，
而把它放进门控会让保守档丢掉 equilibrium kernel 正反方向共享的收益。
`verify_exact_identities.cpp` 同时钉住这份精确性与这个例外。

## 测试

`make test` 执行 `tests/run_tests.sh`：

| 阶段 | 检查内容 |
|------|----------|
| 代价回归 | `tests/fixtures/` 下各夹具的 FLOP 计数，分三档执行（默认 / `-r` / `-s`） |
| 数值校验 | `verify_*` 编译并运行生成代码（semantics_fixes、equilibrium、safety、recombine、parens、store_aware、float_identities、ref_alias 等） |
| 配置契约 | `verify_config.cpp` 链接 `libcse.a`；`verify_counter_prop.cpp` 链接 `libcse_freelb.a` + `libcse.a`，钉住 CLI 无法隔离的 `CSEConfig` 开关与插件注入的 pass |
| pass 契约 | `verify_pass_contracts.cpp` 钉住：默认管线每个 pass 必须能触发、只有 LoopUnroll 可不保效果、跨语句 pass 必须声明写集契约 |
| 模块边界 | `check_layering.py` 检查源码 include 图；`check_public_api.py` 检查公共/内部头划分；核心/插件产物分离，安装头文件 smoke |
| 形状检查 | 对生成文本的 grep 断言，以及 `check_stmt_switches.py`（语句 switch 必须穷举或带 `// partial:` 标记） |
| `csegen` 冒烟 | 生成头中出现预期的代表性特化 |
| latset 表防漂移 | 引擎表 vs FreeLB `lattice_set.h`（无 FreeLB checkout 时跳过） |
| FreeLB 验证脚本 | `verify_{moment,equilibrium,force}.py`（无 FreeLB checkout 时跳过） |

代价模型按**标量 FLOP、向量按 lane 数加权**计费（向量点积为 `2d-1`），已知纯
helper 经 FreeLB 钩子计价（`getnorm2` → `2d-1` 等），DAG 子表达式按**引用次数**
计费——每个使用点一次（codegen 每次重印都计），物化临时只算定义一次，
`totalNodes` 仍为唯一节点数。无法解析的构造显式报告 `unknownLoops` /
`unmodeledCalls`（此时 flops 是下界）。详见 `docs/cost_model_redesign.md`。

示例结果（before → after）：`basic_cse` 11 → 10、`features` 52 → 51、
`equilibrium_d3q19` 323 → 84 FLOPs（−74.0%）、`safety_cases` 24 → 21、
`cost_nested` 247 → 355、
`cost_descending` 35 → 35。

## 仓库结构

```
src/            通用前端、IR、pass、后端与代价模型
plugins/freelb/ FreeLB 配置钩子、latset 解析、.ur.h 发射器，
                以及两个程序入口
tests/fixtures/ //@cse 输入，绑定期望的 FLOP 计数
tests/verify/   数值验证器与 latset 表防漂移检查
tests/csegen/   .ur.h 生成冒烟输入
docs/           架构文档与移植状态
```

## 文档

- [docs/architecture.md](docs/architecture.md) — 流水线、IR、pass、安全模型、
  构建与测试覆盖
- [docs/cost_model_redesign.md](docs/cost_model_redesign.md) — 代价口径
  （按引用计费、向量加权、钩子）
- [docs/freelb_port_status.md](docs/freelb_port_status.md) — FreeLB 集成状态、
  未完成 TODO 与通用/FreeLB 边界

## 已知局限

不做类型检查与模板实例化（类型以字符串表示），解析器无错误恢复，优化仅限标记区域，
只展开常量边界的计数循环。完整列表见
[docs/architecture.md](docs/architecture.md)。

## 许可证

GNU General Public License v3.0，详见 [LICENSE](LICENSE)。
