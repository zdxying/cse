# CSE 优化工具架构文档

## 概述

CSE（Common Subexpression Elimination）是一个独立的 C++17 优化器。它读取带
`//@cse` 标记（也识别 `// @cse`）的 C++ 源码，把每个标记区域独立地走一遍
「Frontend → IR → Passes → Backend」，写出 `<input>.cse`。核心是构建期 DAG 去重与跨语句 CSE；FreeLB 的
latset 解析、计数器传播与 `.ur.h` 生成位于 `plugins/freelb/`。`src/` 不依赖
`plugins/`；项目行为经 `CSEConfig` 钩子与具名管线阶段（`PipelineBuilder`）注入。

## 架构

### 四段流水线

```
源代码 → Frontend (Lexer/Parser/AST) → IR (DAG + 结构化语句) → Passes → Backend (CodeGen)
```

- **Frontend**：词法与语法分析，产出 AST；`//@cse` 区域由 `RegionExtractor`
  先行切出。
- **IR**：AST → DAG 节点图（构建期自然去重）+ 结构化语句树；节点身份、作用域、
  读写/别名模型都在这一层固定下来。
- **Passes**：按 `PipelineBuilder` 的 stage 顺序改写 IR，见「优化管线」。
- **Backend**：`CodeGen` 把 IR 打印回 C++；结构体/模板参数经中性发射模型
  （`model/emit_model.h`）传入，后端不依赖前端 AST。括号、token 边界与 `for`
  初始化子句由 IR 与发射器保证。
- **Driver**：`src/driver/` 把这四段编排起来，是核心库对外的入口；
  `bin/cse` 只做参数解析、profile 选择与文件读写，不再拥有编排逻辑。

每个区域独立处理：一个区域读不了不影响其余，解析失败的区域原样透传。

### 目录结构

```
src/
├── config/
│   └── cse_config.h      # CSEConfig 配置结构
├── model/
│   └── emit_model.h      # 后端发射模型（中性词汇；不依赖其他层）
├── frontend/
│   ├── token.h           # Token 类型定义
│   ├── lexer.h/cpp       # 词法分析器（支持 CSEConfig）
│   ├── ast.h             # AST 节点定义
│   ├── ast_emit.h        # AST → 发射模型的适配
│   ├── parser.h/cpp      # 递归下降解析器（支持 CSEConfig）
│   ├── region_extractor.h/cpp  # //@cse 区域提取
│   ├── diagnostics.h     # Diagnostic / CSEError
│   └── cse_config.h      # 兼容转发 shim → ../config/cse_config.h
├── ir/
│   ├── alias_class.h     # 声明类型 → 别名类别（含 Unknown 保守档）
│   ├── dag_node.h        # DAG 节点定义与身份字段表
│   ├── opcode.h/cpp      # 运算符分类（OpCode）+ 拼写/优先级表
│   ├── statement.h       # IR 语句定义
│   ├── ir_module.h/cpp   # IR 模块（节点池 + 去重）
│   ├── ir_builder.h      # 兼容转发 shim → ../lower/ir_builder.h
│   ├── location.h/cpp    # 读写/别名模型（Location / LocationSet / AliasInfo）
│   ├── stmt_walk.h       # 语句拥有的表达式槽位遍历
│   ├── ir_printer.h/cpp  # 确定性 IR 结构打印（--dump-ir）
│   └── ir_utils.h        # 替换、折叠、按种类重建
├── lower/
│   └── ir_builder.h/cpp  # AST → IR 转换
├── passes/
│   ├── pass.h            # Pass 基类（效果保持 / 跨语句声明）
│   ├── pass_manager.h/cpp # Pass 管理器
│   ├── pipeline.h/cpp    # 具名阶段管线构建器（插件注入点）
│   ├── loop_unroll.h/cpp # 计数循环展开
│   ├── constant_fold.h/cpp    # 常量折叠
│   ├── algebraic_simplify.h/cpp # 代数简化 + 强度削减 + 常量乘法合并
│   ├── reassociate.h/cpp # 加法重结合（按全局频率排序，形成共享前缀）
│   ├── licm.h/cpp        # 循环不变量外提（保守版）
│   ├── cse_pass.h/cpp    # 跨语句 CSE
│   ├── expr_recomb.h/cpp # 表达式重组
│   ├── value_prop.h/cpp  # 值传播
│   ├── dce.h/cpp         # 死代码消除
│   └── cleanup.h/cpp     # 末段清扫
├── backend/
│   └── codegen.h/cpp     # 代码生成（消费发射模型，不依赖 AST）
├── driver/
│   ├── optimize.h/cpp    # 核心 region 驱动（Lexer → IR → Pipeline → CodeGen）
│   └── file.h/cpp        # 文件级驱动（区域提取、拼装、诊断、退出码）
└── analysis/
    ├── cost_model.h/cpp  # FLOP 成本分析
    ├── effects.h/cpp     # 可观察效果签名（效果保持 oracle 与 --verify 用）
    ├── expansion.h/cpp   # 展开预算（ExpansionBudget）与饱和测量
    └── purity.h          # 纯度、可投机性、可共享值的唯一判定处
plugins/
└── freelb/
    ├── cuda_skip.h/cpp   # __xx__ token 过滤器
    ├── config.h          # FreeLB 配置工厂函数
    ├── lattice_resolve.h/cpp  # latset::c/w 常量解析（硬编码查找表）
    ├── counter_prop.h/cpp # 计数器传播（FreeLB 注入的 AfterAlgebra 阶段 pass）
    ├── cse_main.cpp      # bin/cse 入口（FreeLB profile）
    ├── ur_emit.h/cpp     # .ur.h 生成器核心（generateUrHeader）
    └── ur_emit_main.cpp  # bin/csegen 入口
```

## 模块边界与公共契约

### 源码依赖

依赖方向由 `tests/verify/check_layering.py` 强制（allowlist 为空；唯一豁免是
`src/ir/ir_builder.h` 转发 shim）：

```
config/  model/                叶子词汇：不 include 其他项目层
  ↑
frontend/                      -> config, model, frontend
ir/                            -> config, model, ir
lower/                         -> config, model, frontend, ir, lower
analysis/                      -> config, model, ir, analysis
passes/                        -> config, model, ir, analysis, passes
backend/                       -> config, model, ir, backend
driver/                        -> config, model, frontend, ir, lower, analysis, passes, backend
plugins/                       -> 任意核心层
```

- `config/` 是 `CSEConfig`（`Token`/`OpCode`/`DAGNode`/`IRModule` 只做前置声明）；
  `model/` 是后端发射模型。
- `lower/ir_builder` 是唯一同时依赖 frontend 与 ir 的桥；`src/ir/` 不再 include
  `frontend/`，`src/backend/` 也不再 include AST。
- `src/` 不得 include `plugins/`；`plugins/` 只能反向依赖核心。
- 旧路径 `src/frontend/cse_config.h` 与 `src/ir/ir_builder.h` 保留为转发 shim；
  后者是检查脚本唯一豁免的文件。

### 产物与安装

- `bin/libcse.a` / `libcse.so`：只由 `src/` 对象组成；`bin/libcse_freelb.a`：
  只由 `plugins/freelb/` 对象组成。`bin/cse` / `csegen` 静态链接两者。
- `make test` 断言核心库不含 plugin 对象，并在安装到临时 prefix 后用
  `include/cse/` + `libcse.a` 编译运行一个 smoke：它只包含 `cse.h`，定义第三方
  自定义 pass、经 `PipelineBuilder` 注入，并由 `driver::optimizeRegion` 运行。
- `make install` 安装核心静态/动态库、`cse`/`csegen`、`include/cse/`、
  `bin/cse-config` 与 `lib/pkgconfig/cse.pc`；插件库与插件头文件不安装。
- 消费方用 `cse-config --cflags` / `--libs`（或 `pkg-config cse`）取编译与链接
  参数，不必知道安装布局。版本由 `CSE_VERSION`（默认 `0.1.0`）同时写入
  `cse-config --version` 与 `cse.pc`。

### 公共 API

`src/cse.h` 是公共 umbrella 头，消费方用 `#include "cse.h"` 即可拿到稳定面：
`CSEConfig`、`IRBuilder`、`IRModule`、`Pass`、`PassManager` / `PipelineBuilder`、
`CodeGen`、`Lexer` / `Parser` / `RegionExtractor`，`driver::optimizeRegion`
（region 级的 parse → pipeline → emit）与 `driver::optimizeFile`（区域提取、
拼装、诊断与退出码），以及 `analysis/` 与 `ir/` 的查询（纯度、效果、位置/别名、
成本）。

公共头与内部头的划分由 `tests/verify/check_public_api.py` 强制：每个头必须
显式归类；公共头只能 include 公共头且能独立编译；umbrella 必须覆盖全部公共头。
内部头包括兼容 shim（`frontend/cse_config.h`、`ir/ir_builder.h`）、调试打印
（`ir/ir_printer.h`）与具体 pass 头（组合通过 `PipelineBuilder`，不直接依赖
pass 类）。内部头仍随 `make install` 安装，但不属于稳定性承诺。

这些都是 C++ 源码级接口；当前没有 ABI 版本或 symbol visibility 承诺
（`libcse.so` 默认导出）。`PassManager::createDefault` 保留为兼容入口，新扩展应使用
`PipelineBuilder` 的具名阶段。

## 配置系统

`CSEConfig`（`src/config/cse_config.h`）是前端与 pass 的唯一配置入口；默认值
保守，适用于通用 C++。

| 类别 | 字段 | 作用 |
|------|------|------|
| 前端 | `tokenFilter` / `simplifyBraceInit` | 跳过指定 token；`T{expr}` 是否简化为 `expr`（关闭时保留为 `(T)expr`） |
| 数值授权 | `assumeNumericCommutative` / `assumeNumericAssociative` / `allowFpReassoc` / `allowUnsafeFpIdentities` / `assumeFloatOperands` | 交换/结合律、浮点重排、特殊值恒等式、无法证明 kind 时的浮点假设；见「代数规则的授权档」 |
| 纯度/别名 | `isPureFunction` / `noAlias` | 注册项目纯函数；声明不同指针/引用参数互不别名 |
| 类型事实 | `typeAliases` / `valueTypeNames` | `optimizeFile` 扫描到的文件级 `using`/`typedef`/结构体名；项目 profile 可预填（如 FreeLB 的 `T`/`CELL`） |
| 项目钩子 | `resolveName` / `lowerVectors` / `vectorDim` / `isVectorType` / `isVectorProducingCall` / `vectorLocalName` / `valueTypeOf` / `constBindings` | 名字→常量、向量降级、值类型映射、非类型模板实参等通用扩展点 |
| 成本钩子 | `vectorLanes` / `callResultLanes` / `callCost` / `binaryOpCost` | `CostResult` 口径的 lane 与调用成本 |

```cpp
// 通用 C++ 模式（保守）：不假设交换/结合，未知调用视为有副作用
cse::CSEConfig config;

// FreeLB/CUDA 模式（激进）：开启数值代数规则，注册 lattice 访问器为纯函数，
// 并注入 resolveName / 向量降级等钩子
cse::CSEConfig config = cse::freelb::createFreeLBConfig();
```

### CLI 与结果契约

- 默认使用 FreeLB 配置。`-s/--safe` 切换到 FreeLB 的保守档：保留 token 过滤，
  关闭全部数值假设/授权档，同时关闭 `simplifyBraceInit` 与纯函数注册。
- `--generic` 使用纯 `CSEConfig`：不启用 FreeLB token 过滤、向量钩子或 lattice
  pass，且与 `--lattice` 互斥；该档下 `-s` 是 no-op（默认值本就保守）。
- `-r/--recombine` 请求 `ExprRecombine`，并单独授予它所需的
  `allowFpReassoc`；`-s -r` 仍会做因子提取，其它假设档保持关闭。
- 每个 `//@cse` 区域独立走完整流水线。解析失败的区域**原样输出**，诊断按
  `文件:行:列` 报出（行号是文件中的行，不是区域内的偏移）。
- 退出码：`1` = 没有 `//@cse` 标记或输入/输出文件打不开（不产生输出文件），
  `0` = 所有标记区域都可读（不可支持但合法的区域是 no-op，不影响退出码），
  `2` = 部分区域读不了、原样透传，`3` = 全部区域都读不了，`4` = 内部不变量被破坏或
  `--verify` 失败。
- 区域提取、逐区域优化、跳过诊断与退出码映射统一由 `driver/optimizeFile`
  （`src/driver/file.cpp`）负责；CLI 只做参数解析、profile 选择与文件读写。
- `optimizeRegion` 对含预处理指令、或 `using`/`namespace` 与其他顶层类别混合的区域
  返回 `SkippedUnsupported`（无法保持源码顺序）；函数+结构体可以安全地 struct-first
  发射，因此不拒绝。namespace 内部的混合类别同理跳过。
- 找到标记区域后，输出文件在最后统一写出：返回 0/2/3/4 就一定有输出文件；没有标记
  （退出 1）则不写。这把「出错」与「崩溃」区分开。
- `--verify` 让 `PassManager` 在每个 pass 前后比较可观察效果；违反效果保持时退出 4。
- 展开预算（`OptimizeOptions::budget`）由驱动在每个 pass 后检查；超限区域原样透传，
  计入 skipped-unsupported，诊断码 `CSE-REGION-BUDGET`，退出码仍为 0（可读但选择不优化）。

FreeLB 特定逻辑位于 `plugins/freelb/`：

- `cuda_skip.h/cpp` — 过滤 `__any__`、`__host__`、`__device__` 等 CUDA 注解。
- `config.h` — FreeLB 默认配置工厂与纯函数注册。
- `lattice_resolve.h/cpp` — lattice 常量/点积解析。
- `counter_prop.h/cpp` — 注入在代数简化之后的计数器传播。
- `ur_emit.h/cpp` + `ur_emit_main.cpp` — `.ur.h` 生成（`bin/csegen`）。
- `cse_main.cpp` — 通用 CLI 驱动（`bin/cse`）。

## 正确性与安全模型

通用模式下优化保持可观察效果。以下规则由 `analysis/purity.h`、`ir/location.h`、
`IRBuilder` 与 `LoopUnroll` 共同执行；`--verify` 额外用 `analysis/effects.h` 在
每个 pass 前后比较效果的 multiset 与相对顺序（只有 `LoopUnroll` 允许复制效果）。

1. **效果/纯度**：调用默认视为有副作用，`createCall` 仅对纯调用去重；不纯调用
   不被合并、不跨语句提取。内建数学函数白名单只匹配**限定名**的自由调用
   （`std::sqrt`）：裸名 `max`/`min`/`abs` 可能解析到用户定义的同名函数，同名
   **成员**调用（`s.sin(x)`）同样不查白名单；其余情况只有 `isPureFunction` 判真
   才算纯。任何把两处出现折叠为一处的重写，都要求被折叠的子表达式**深纯**
   （`isReferentiallyTransparent` 递归检查全部操作数）：`DAGNode::pure` 是逐节点
   的，`createBinaryOp` 一律置 `true`，所以 `f() + 1.0` 顶层 `pure` 为真而内部
   调用不纯，浅检查会把它当作可重复求值。丢弃一个值是否安全由
   `hasObservableEffect` 回答（不纯调用、`++`/`--`、表达式形式的赋值）；
   `analysis/effects.h` 的 `--verify` 签名只统计不纯调用与 inc/dec，值位置的赋值
   表达式在 build 期以 `CSE-BUILD-ASSIGN-EXPR` 拒绝，因此 store 复制不靠该签名兜底。

2. **内存与别名**：IRBuilder 预扫描得到只读根（已声明、未被写、未传入调用，且
   不是未获 `noAlias` 许可的指针/引用根）；仅只读根的 load 可去重/跨语句共享，
   可变/未知根的 load 每次独立，避免跨 store 复用。`const T*` / `const T&` 参数
   **不**自动视为只读根：`const` 只承诺"不通过它写"，不承诺没有别的指针/引用指向
   同一块内存（`f(x, x)` 会让 `f(const V& v, V& w)` 的 `v`、`w` 指向同一对象）；
   `*`、`&`、`[` 形参一视同仁，都靠 `noAlias` 才恢复共享。`noAlias` 只分隔
   **不同参数**：函数自己制造的别名（`double* q = p;`、`double* p = arr;`）以及调用方
   可能传入的全局地址仍会使参数读失效；局部指针/数组根永远按可别名根处理。
   区域外 `using`/`typedef`/结构体名的事实由 `driver::optimizeFile` 在 token 级扫描后
   写入 `CSEConfig::typeAliases` / `valueTypeNames`。扫描只采信**文件（全局）作用域**的
   声明：函数内 `using`、模板形参、`#if` 条件和类成员都不作为事实；同名冲突或无法解析
   的拼写落到 `AliasClass::Unknown`，在 `!noAlias` 时与指针/引用参数一样按可别名根处理
   （DCE 不得把它当私有存储删除）。模板别名（`R<T>` 可能是 `T&`）同样保持 Unknown。
   `AliasInfo` 把任一可别名根上的写视为可能影响其他可别名根的读，唯一例外是
   `noAlias` 下的两个不同参数根。项目（FreeLB）通过 `CSEConfig` 提供 `T`/`Vector`
   等按值类型，核心不硬编码这些名字。

3. **赋值可见性**：变量按名字驻留，重新赋值不产生新节点，所以跨语句的改写必须显式
   检查写操作——`CSEPass` 只把子表达式提到"定义点到每个使用点之间都没有写入其
   操作数"的位置，`ValueProp` 只内联初值依赖的变量在整个函数内都没被写过的定义。
   这与第 2 条是同一条原则，只是作用于**标量变量**而非内存访问。元素/成员写也算
   写：`a[i] = x;` / `p->f = x;` 写的是 lvalue 的**根**变量，各处扫描通过
   `ir/location.h` 的 `collectWriteLocations` 记录；只记根是刻意的，因为可能有
   别的指针指向同一对象。`VarDecl` 不记入（它引入新名字，不是覆盖已有值）。这类
   写在 IR 里是结构化语句 `AssignIR`（`targetExpr` + `value`），与 `lowerVectors`
   无关。值位置的赋值表达式（`y = (x += 1)`、`(x = a) * 2`）没有 IR 节点，
   builder 会以 `CSE-BUILD-ASSIGN-EXPR` 拒绝整个区域并原样透传，而不是丢掉或
   复制那次写。

4. **支配安全与可投机性**：出现在 `if`/`else`/循环内的子表达式标记为 nested，
   不参与顶层提取，避免把条件执行的计算提升为无条件计算。表达式级守卫
   （`c ? x : y` 的 x/y、`a && b` / `a || b` 的右操作数）另按 `isSpeculatable`
   判定：
   `isReferentiallyTransparent` 回答"能不能重复/移动"，`isSpeculatable` 回答
   "能不能在源码不会求值的位置求值"，两者只在陷阱处分歧。于是
   `k ? a*b : 0` 里的 `a*b` 仍被共享，而 `k ? 1/k : 0` 里的除法不会；把整个
   三元/`&&` 提取是安全的（它保留内部短路）。顶层 `if` 的**整个条件**也属于守卫
   上下文：`10/k` 不得被单独提到条件之外，但整个 `k && 10/k` 可以作为一个临时量移动。

5. **作用域与生成名**：IRBuilder 维护作用域栈并对遮蔽变量 alpha-rename
   （如 `y__s_1`），判据覆盖仍在作用域内的同名、已 pop 的兄弟作用域的同名，以及
   region 读或写但不声明的外部名字。构建前会预扫描函数中出现的全部标识符并
   `reserveName`，因此稍后才读到的外部名（`x__s`）也不会与 alpha-rename 撞节点。
   所有 invent 出来的名字（builder `*__s*`、展开 `*__u*`、CSE `_cse_*`、LICM
   `_licm_*`）都经 `IRModule::freshName` 分配，保证不等于任何已驻留变量名或已预留名。

6. **循环展开前提**：仅当下列条件全部满足才展开，否则保留循环：

   - 循环体内每个局部声明都能被内联消除（初始化表达式为纯、非变量、不被重新赋值）
     或安全改名；这避免把同一局部变量跨迭代共享、进而被误当作循环不变量。
   - 循环变量未被循环体改写（`i++`），否则常量替换会得到 `0++`。
   - 循环变量不被循环语句之外读，否则展开删掉它的声明会让那个读悬空。
   - 循环体不含属于本循环的 `break`/`continue`，否则展开会把它们移出所命名的循环。
   - 计数器声明类型可精确识别为基本整型/浮点或标准无符号 typedef（`int`/`unsigned`/
     `long`/`double`/`float`/`size_t`/`uint32_t`…）：替换常量携带声明类型
     （`(double)2`、`(unsigned int)0`、`(size_t)0`），避免 `4/i` 变整除或回绕变负数；
     `bool`、`char`、项目自定义 typedef、`auto i = 0u` 不展开。无符号计数器与负常量
     比较（`i < -1`）时也保留循环，因为普通整数替换会翻转比较结果。

   「被改写」的判据是 `collectWriteLocations`，覆盖 `++`/`--` 与以表达式形式书写
   的赋值；「循环外被读」的判据是整函数读集减去本循环语句（body + cond + update）
   的读集。

7. **代码发射**：IR 树的右子节点在同等优先级下一律保留括号，因为浮点下
   `a - (b - c)`、`a / (b * c)` 甚至 `a * (b * c)` 与去掉括号后的形式都不等价。
   前缀 `-`/`+` 的操作数若自身以同号开头（如折叠出的常量 `-5`）必须加括号，否则
   `-(-5)` 会打成 `--5`；`for` 的初始化子句无论是声明还是赋值都要发射，否则
   `for (i = 0; …)` 会退化成 `for (; …)`。

代数规则默认关闭，按**授权类型**分成四档：

| 开关 | 授权 |
|------|------|
| `assumeNumericCommutative` / `assumeNumericAssociative`（联合生效） | 交换/结合律重排（叶子排序、乘法链常量合并）。**精确恒等式不受此门控** |
| `allowFpReassoc` | 浮点加法重排（`Reassociate`）、乘法链重排（`normalizeProduct`）、公因子提取（`ExprRecombine`；`-r` 单独授予该项） |
| `allowUnsafeFpIdentities` | `x*0→0`、`x-x→0`、`0/x→0`、`x/x→1`、`x+0→x`、`0-x→-x`（在 `0`/`±inf`/`NaN`/符号零处改变结果）；以及 `Cleanup` 的加法链合并（`x=0; x=x+a; x=x+b → x=a+b`，丢弃累加器前导 `0`） |
| `assumeFloatOperands` | 数值 kind 无法证明的操作数（load、调用、模板相关成员）按浮点处理。影响零恒等式替换常量的 kind，以及删除浮点常量（`1.0`/`0.0`）时的 kind 判定；可证明的整型始终优先。FreeLB profile 开启，`-s` 关闭 |

精确档（逐位精确的恒等式，见「代数简化」）在任何档位都运行，包括 `-s`。默认档
（FreeLB profile）打开全部假设/授权档；`-s` 关闭它们，并关闭 brace-init 简化与
纯函数注册。

这四条零恒等式（`x*0`、`x-x`、`0/x`、`x/x`）替换的是**整个表达式**，所以替换出
的常量必须携带表达式的 int/float kind——对 double 发射整型 `0` 会把外层 `/ 4`
变成整除。kind 由 `joinNumericKind` 推断，而 load 的 kind 不可证（`Unknown`），
于是授权由 `assumeFloatOperands` 单独给出：开启后 `0 * cell[i]` 折成 `0.0`。
**可证明的整型始终优先**：`(0 * k + 2) / 4` 在开启时仍是整数除法。一个有**浮点
字面量**的零乘积（`0.0 * a[i]`）不需要任何授权，按 usual arithmetic conversions
即可证明。

## 优化管线

默认管线按以下顺序执行（方括号为可选/受配置门控的环节；`Resolve` / `PostAlgebra`
是 `AfterUnroll` / `AfterAlgebra` 两个插件阶段的旧称，阶段表见「插件注入」）：

```
[LoopTargetLocalize] → LoopUnroll → [Resolve] → ConstantFold → AlgebraicSimplify
  → [PostAlgebra] → [ReadMaterialize] → [Reassociate] → LICM → CSEPass
  → [ExprRecombine → AlgebraicSimplify] → ValueProp → DCE → Cleanup
```

方括号中的 `LoopTargetLocalize` / `ReadMaterialize` 仅在 `noAlias` 许可下接线。

| Pass | 功能 |
|------|------|
| **LoopTargetLocalize** | 仅 `noAlias`：把循环内对引用参数/向量 lane 的自更新局部化为私有累加器，循环后一次性写回；保留原运算顺序，拒绝别名读取、impure call、循环控制与不支持的形状 |
| **LoopUnroll** | `for (i=0; i<N; ++i)` 展开为 N 条语句，并内联/改名循环体局部变量 |
| **Resolve** | 插件 Pass（`PipelineStage::AfterUnroll`）：解析 `latset::c/w` 为常量/点积（FreeLB） |
| **ConstantFold** | 编译期计算常量表达式 |
| **AlgebraicSimplify** | 精确恒等式始终运行；交换律排序与常量乘法合并受 `numeric_`/`allowFpReassoc` 门控；特殊值恒等式另有 `allowUnsafeFpIdentities` |
| **PostAlgebra** | 插件 Pass（`PipelineStage::AfterAlgebra`），FreeLB 注入 **CounterProp**：直线计数器解析（`tensor[i]→tensor[0]`）、降级向量局部索引（`unew[1]→unew_1`）、常量条件折叠 |
| **ReadMaterialize** | 仅 `noAlias`：在直线赋值段内把只读根的 `ArrayAccess` 读取提前物化到 `auto` 局部量，搬过对其它根的别名写入；保留出现顺序，拒绝自身根写入、非参数别名写入、调用/除法/控制流、守卫位置（三元臂/`&&`/`||` 右侧）与段内声明名依赖 |
| **Reassociate** | 加法项按全局出现频率重排，使对称语句共享不变前缀（需 `assumeNumericAssociative` **且** `allowFpReassoc`） |
| **LICM** | 保留循环中的不变量提升：候选须深纯、无副作用、可投机，且不读循环内写/声明名；只处理直接位于 Block 的循环 |
| **CSEPass** | 跨语句公共子表达式提取（含别名/干扰写检查，见安全模型第 2–4 条） |
| **ExprRecombine** | 乘法因子提取（`-r` 启用；除法与不纯节点不参与） |
| **ValueProp** | 内联简单初值到使用处（初值依赖的变量须在整个函数内未被写过） |
| **DCE** | 删除死声明（未初始化/零初始化且未被读写）与死存储（私有存储、无副作用右值） |
| **Cleanup** | 末段清扫：删除没被读也没被写的零初始化/常量初始化声明、自赋值；合并链式赋值 |

### 插件注入

管线由 `PipelineBuilder`（`src/passes/pipeline.h`）构建：默认序列在构造函数里固定，
每个可选环节旁都有一个具名阶段；即使相邻的 pass 被配置门控掉，阶段本身仍然存在，
所以任何档位都能在同一个位置注入。

| `PipelineStage` | 位置 |
|---|---|
| `AfterUnroll` | `LoopUnroll` 之后、常量折叠之前 |
| `AfterAlgebra` | 第一次 `AlgebraicSimplify` 之后 |
| `BeforeReassociate` | `AfterAlgebra` 之后、`Reassociate`/`LICM`/`BeforeCSE` 之前 |
| `BeforeCSE` | `Reassociate`（若启用）之后、CSE 之前 |
| `AfterCSE` | CSE 与可选的 `ExprRecombine` 块之后 |
| `BeforeValueProp` | CSE/重组之后、值传播之前 |
| `BeforeCleanup` | DCE 之后、`Cleanup` 之前 |
| `BeforeEmit` | `Cleanup` 之后 |

```cpp
cse::PipelineBuilder builder(config, enableRecombine);
builder.insert(cse::PipelineStage::AfterUnroll, resolvePass);
builder.insert(cse::PipelineStage::AfterAlgebra, counterProp);
PassManager pm = builder.build();
```

同一阶段的多次 `insert` 按插入顺序执行；null pass 被忽略。`build()` 消费 builder
（每个 builder 只构建一次）。FreeLB 分别通过 `plugins/freelb/lattice_resolve` 与
`counter_prop` 注入 `AfterUnroll` 与 `AfterAlgebra`，核心 `src/` 不依赖任何项目。

旧的两个位置参数入口保留为兼容包装，内部就是上面的 builder：

```cpp
static PassManager createDefault(const CSEConfig& config,
                                 bool enableRecombine = false,
                                 std::unique_ptr<Pass> resolvePass = nullptr,
                                 std::unique_ptr<Pass> postAlgebraPass = nullptr);
```

`resolvePass` 等价于 `insert(PipelineStage::AfterUnroll, ...)`，`postAlgebraPass`
等价于 `insert(PipelineStage::AfterAlgebra, ...)`。新插件代码应直接使用
`PipelineBuilder`。

## Pass 行为

### DAG 自然 CSE 与 IR 身份

IR 构建期即完成自然去重：节点由按种类划分的工厂创建并 `intern`，结构相同且
`pure` 的节点复用；`createNode` 与 `intern` 都是 private，节点只能经由工厂产生。

身份字段表只写一处：`CSE_DAGNODE_IDENTITY_FIELDS`（`src/ir/dag_node.h`）列出决定
"两个节点是否同一节点"的全部字段，`DAGNode::sameContentAs()` 与
`computeHash()` 都展开这个宏——被比较的集合与被哈希的集合按构造相同。`pure` 也在
身份字段中；`numText` / `symbol` 刻意不在（同一个常量节点只有一份拼写）。
`IRModule::verify()` 在每个 pass 之后检查不变量（debug 构建下断言）；
`tests/verify/verify_node_identity.cpp` 从外部钉住这张表。

**局限**：只识别结构完全相同的表达式，不识别代数等价（如 `(a*b)*c` ≠
`a*(b*c)`）。

### 跨语句 CSE（CSEPass）

候选是至少出现在两条顶层语句中的非叶节点。语句级 nested 节点整体排除；表达式级
守卫节点只在该节点 `isSpeculatable` 时提取。顶层 `if` 的整个条件树也属于守卫上下文，
分支则作为 nested 排除。每个候选在提出前检查定义点到每个使用点
之间没有写入其操作数（`writesPerStmt`），并把引用别名闭包展开到 referent。
依赖收集（`collectStableReadNames`）只跳过裸函数名的 callee；成员/箭头 callee 的
receiver（`c.getOmega()` 的 `c`、`p->getOmega()` 的 `p`）计入读集，因此不纯调用或写
会阻止跨语句复用，而没有任何干扰写的成员调用仍可共享。

提取循环维护增量的 node→statement 索引：写集只算一次，替换只走候选的使用语句，
插入后只重算受影响语句的节点集。仍逐个提取（替换会重建父节点，改变子表达式的使用
次数），索引移位与候选重建在最坏情况下仍是超线性的。具体耗时随输入形状与机器变化，
性能声明须连同命令一起重测。

### 结构化控制流

IR 使用嵌套结构表示控制流，而非 CFG：

```
ForLoopIR
├── init: StmtIR
├── cond: DAGNode*
├── update: DAGNode*
└── body: StmtIR (通常是 BlockIR)
```

### 常量折叠（ConstantFoldPass）

BinaryOp 的两个操作数都是 Constant 时，Add/Sub/Mul/Div 与比较在编译期计算
（`foldConst`）。

**除数为 0、整数除法不整除、结果非有限或操作数为符号常量时不折叠。** 整数除零
是未定义行为、浮点除零是 inf/NaN，`0` 是唯一对两者都错的答案；表达式原样保留。

**常量文本保留字面量拼写，int/float 类型参与身份。** `createConst` 只在调用方未
给出拼写时才自行格式化：整数值的浮点（`isFloat`）补 `.0`，整数值的整数发射为裸
数字；源码里的 `1e16` / `0.5` / `-0.0` 按原样发射。常量的 int/float 类型
（`isFloat`）是节点身份的一部分——`4/3` 与 `4.0/3` 是不同节点、不同值，折叠与
去重都必须保留这一位；`numText`（拼写）不参与身份。codegen 对下标位置仍强制发射
整数字面量。

### 代数简化（AlgebraicSimplifyPass）

规则分两档：**精确档**始终运行（每条都逐位精确，含 `±0.0`/`±inf`/`NaN`/次正规
数，故 `-s` 与裸 `CSEConfig` 也保留），**假设档**按开关门控。

**精确档（无需任何假设）：**

- `a * 1 → a`，`1 * a → a`
- `a - 0 → a`（两个符号零都精确），`a / 1 → a`
- `--a → a`（双重否定消除；不碰 `--x` 前缀自减）
- `a + (-b) → a - b`，`a - (-b) → a + b`
- `x * 2 → x + x`（操作数须是叶子（变量/常量）且深纯 `isReferentiallyTransparent`；
  非叶操作数保持乘法——重写会复制整个子树，下一次 `* 2` 又会复制刚生成的 Add，
  `x*2*2*...` 因此只有 O(n) 个节点却有 2^n 个展开项，递归走查与 codegen 会爆栈或
  输出爆炸）
- `(-a) * (-a) → a * a`
- `a * (-b) → -(a * b)` 等符号规范化。唯一例外：`0 * inf` / `inf * 0` 产生的
  NaN 符号位与源码不同；NaN 的符号/payload 不是 IEEE-754 的可观察值，`isnan` 与
  所有比较都不区分，故仍留在精确档。`verify_exact_identities.cpp` 同时钉住两半：
  非 NaN 操作数逐位精确，NaN 仍是 NaN。

**假设档（需 `numeric_` = 交换律 ∧ 结合律）：**

- 交换律排序：叶子节点按常量优先、变量名字典序排列，促进后续 CSE 匹配
- 乘法链重排：常量因子合并 + 左结合重建（另需 `allowFpReassoc`）

**另需 `allowUnsafeFpIdentities`（在 `0`/`±inf`/`NaN`/符号零处改变结果）：**

- `a + 0 → a`，`0 + a → a`（`a = -0.0` 时和为 `+0.0`）
- `0 - a → -a`（`a = +0.0` 时差为 `+0.0`，而 `-a` 是 `-0.0`）
- `a * 0 → 0`，`0 * a → 0`
- `0 / a → 0`
- `a - a → 0`，`a / a → 1`

注：`x + 0` 因符号零**不精确**，而 `x - 0` 精确——两者不可混为一谈。常量匹配要求
`symbol.empty()`：符号常量（如 `ns::w<T>(1)`，为发射保留）带真实数值但**不是**
数值字面量，不能被折掉（与 `normalizeProduct` 的常量折叠守卫一致）。

### 表达式重组（ExprRecombinePass）

分配律方向的公因子提取（`-r` 启用），只对乘法生效：

- `a * x + a * y → a * (x + y)`
- `a * x + b * x → (a + b) * x`
- `a * x - b * x → (a - b) * x`
- `a * x + a → a * (1 + x)`，`a * x - a → a * (x - 1)`

四种左右组合都会尝试。两条硬约束：

- **除法永不参与**。IR 不携带类型信息，`a / x + b / x` 只在精确除法下等于
  `(a + b) / x`；对整数 `3/2 + 1/2 == 1` 而 `(3+1)/2 == 2`，所以既不能输出 `/`
  形式，更不能输出 `*`。
- **公因子必须通过 `samePureExpr`**（`a->pure && b->pure && sameExpr(a, b)`）。
  该重写把两处文本出现折叠为一处，所以带副作用的调用、可写位置的 load 都不能作
  公因子；结构相同并不意味着可以互换。

跨组合（如 `la*lb + ra*la → la*(lb+ra)`）需要 `+`/`*` 满足交换律，因此挂在
`assumeNumericCommutative` 上；直组合（`la==ra`、`lb==rb`）与 `a*x ± a` 的形态归一
无条件生效。

### 值传播（ValuePropPass）

内联简单初值到使用处，消除中间变量：

```cpp
double val = a;       // 初值是 Variable → 可内联
double t = val * val; // 内联后: double t = a * a;
```

`double val = a * x;` **不会**被内联——`isCheapShareableValue`
（`analysis/purity.h`）只接受 Constant / Variable / MemberAccess / ArrowAccess
（后者基须为 Variable），任何 `BinaryOp` 都会被拒绝。

安全约束：

- 只内联上述"零成本"表达式；
- 只内联可平凡删除的声明（`VarDeclIR::triviallyDeletable`）：类类型
  `Guard g = 1.0;` 的构造/转换不在 IR 中，内联并删除声明会丢掉这些效果；
- 被内联的变量本身不得被重新赋值（预扫描 `collectWriteLocations` 得到
  `reassigned`，再经 `AliasInfo::closeWrites` 把引用局部变量的写展开到其 referent）；
- 不得内联某个引用的 referent（`AliasInfo::isAliasedReferent`）：`double& r = v;`
  的初值是 lvalue 绑定上下文，把 `v` 换成它的值会得到 `double& r = 0.5;`；
- 初值读取的变量不得在整个函数内被写过（`initDepsStable` 经
  `AliasInfo::writeAffectsRead` 查同一 `reassigned`），否则
  `double t = a; a = b; return t;` 会被改写成 `a = b; return a;`；
- 初值的数值 kind 与声明类型不一致时，先插入到声明类型的 cast
  （`double d = i` 内联为 `(double)i`），否则 `d / 4` 会退化成整除；
  类型不能写作 cast（`auto`、引用、数组）时保留声明，不内联；
- 不内联函数参数本身——但"以只读参数为初值的局部"可以内联；
- 只处理 `VarDecl` 初值；`Assign` 的右值不内联。

### 死代码消除与末段清扫（DCEPass / CleanupPass）

DCE 删除两类死代码，迭代至不动点（每轮重算读集与写集）：

- 未初始化或零初始化的局部声明，且既没被读也没被写，并且声明类型可平凡删除
  （`VarDeclIR::triviallyDeletable`：内置标量/指针/标量数组，或 `auto` 等编译器临时量）。
  类类型（`CSEConfig::valueTypeNames`、向量）可能带有 IR 未建模的构造/析构或成员初始化，
  即使零初始化也保留（`Guard g;` 不删）；
- 目标是本函数私有存储、读计数为 0、右值无副作用的赋值。

**赋值的三条独立不删除条件：**

| 条件 | 反例 |
|------|------|
| 复杂 lvalue（`a[i] = v;`、`p->f = v;`）写的是内存，lvalue 不是一个可推理的名字 | —— |
| 目标不是本函数**私有存储**（值形参、本模块的 `VarDecl`；引用形参/引用局部不算，指针算） | `g = a;` 对全局的写不能删；`void setv(double& v) { v = 1.0; }` 写的是调用者对象 |
| 右值本身有副作用（`hasObservableEffect`：不纯调用 / `++` `--` / 表达式形式的赋值） | `unused = y++;` 删除后 `y` 的增量消失 |

`reads` 与 `written` 每轮重算，所以"删除赋值 → 下一轮释放声明"会自行收敛。DCE
递归进入 `if`/`for` 嵌套块。

末段 `CleanupPass` 做清扫：删除没被读**也没被写**的零初始化或常量初始化声明
（与 DCE 共用 written 判定）、删除自赋值（`u_value[i] = u_value[i];`）、合并链式
的声明赋值与赋值语句。`pruneBlock` 递归进入 `if`/`for` 体与嵌套 `{ }`
（`pruneNested`），每层作用域独立清理。

**链式合并受 `allowUnsafeFpIdentities` 门控**：`x = 0; x = x + a; x = x + b`
合并为 `x = a + b` 时丢掉了累加器的前导 `0`，这正是 `x + 0 → x` 那条符号零恒等
——`a = b = -0.0` 时原式得 `+0.0`、合并式得 `-0.0`（`1.0/x` 因此从 `+inf` 变
`-inf`）。默认档合并，`-s` 档保留原链。

### 循环展开（LoopUnrollPass）

将 `for (i = 0; i < N; ++i)`（N 为字面常量）展开为 N 条语句：克隆循环体、用**携带
计数器声明类型**的常量替换循环变量、把结果直接拼接进父 Block（保证跨语句 CSE 可见）。
`double i` 得到 `(double)2`，`unsigned i` 得到 `(unsigned int)0`，因此 `4/i` 与回绕语义
保持不变；类型无法精确识别、或 unsigned 计数器与负常量比较时不展开。`auto t = i` 的
初始化式也使用带类型的常量，否则 `t` 会被推成 int。循环体局部若仅在该循环体内使用则
内联并删除声明；
若被改写（`t++;`）则改名（`t__u0` …）而非内联，否则内联会把 `t` 代进它自己的 `++`。
体内局部的初值若读取可别名根，也不会跨对另一可别名根的写内联（否则会把读移过写）；
这类局部同样按迭代改名。展开前提见「正确性与安全模型」第 6 条。

单个循环的 `maxUnroll`（64）不限制嵌套乘积：`unrollStmt` 先展开内层、再按外层次数克隆，
所以每个函数另有 65536 条语句的**聚合预算**（克隆前按“已展开循环体语句数 × 迭代次数”饱和
计费）。超出预算时保留该层循环——这是合法的 no-op，不是错误；小范围嵌套仍应完全展开。

### 加法重结合（ReassociatePass）

将 `+`/`-` 链展平为带符号项，按每个带符号项在函数中的出现频率降序重建。出现频率
高的项排在前面，使对称语句（如 D3Q19 的 ± 方向对）形成相同的不变前缀，随后由 CSE
提取。带可观察效果的项不越过对它所写状态的读（`analysis/effects.h` 的效果顺序
oracle 也钉住这一点）。

展开项数按**出现次数**（不是唯一节点数）计：LoopUnroll 内联出的共享加法 DAG
（`w_k = w_{k-1}+w_{k-1}`）有 O(k) 个节点但有 2^k 项。单根上限 4096 项；超限时该根
保持原式，不再重建为逐项节点链。频率统计与重写都带 visited/记忆化，避免共享 DAG 上的
指数级重复遍历。

### 循环不变量外提（LICMPass）

只处理直接位于 `Block` 的循环；循环体可以是单语句（前导块取父 `Block`）。候选必须同时满足：

- 深纯 `isReferentiallyTransparent`：`pure` 不向父节点传播，`f() + 1` 是浅纯的 `BinaryOp`；
- 无副作用 `hasObservableEffect`：表达式形式的赋值也是副作用；
- 可投机 `isSpeculatable`：循环可能零次执行，`1/k` 和内存访问不得提前求值；整个三元 /
  `&&` / `||` 可以提升，守卫留在临时量内部；
- 不读循环内任何写（`AliasInfo::writtenBy(loop)`，覆盖 init/cond/update/body，并按引用闭包）
  且不读循环内声明的名字（循环体局部变量在循环外不在作用域）。

提升形式是循环前的 `auto _licm_N = expr;`，循环内所有引用替换为该变量。`crossesStatements()`
为真，因为计算从循环体移到了前导语句。`ValueProp` 之后新暴露的不变量不会二次提升：管线只跑
一次 LICM。零次循环时纯表达式会多做一次计算；这是可投机提升的代价，不是语义变化。

### 前端 C++ 子集

前端是面向内核子集的递归下降解析器。它支持命名空间/`using`/`typename`/`class`
模板前缀、`static`/`const`/`inline` 修饰、引用与指针形参、参数/局部声明中的
`unsigned int` 复合拼写、`T{expr}` 括号初始化（`simplifyBraceInit` 控制是否简化；
关闭时保留为 `(T)expr`）、
前后缀 `++`/`--`、一元 `+`、科学计数法与浮点后缀、`f(void)` 空形参表、
`<<`/`>>` 与位算子，以及 `latset::c<LatSet>(k)` 这类不透明模板调用。
模板实参与 `<` 比较的区分规则：`ident<…>` 仅在实参列表合法、且 `>` 后紧跟
`(`/`::`/`.`/`->`/`[` 时才算模板 id，否则按 `<` 比较解析。

不支持的构造：字符串/字符字面量（区域会被跳过并原样输出）；预处理指令不建模
——词法器发出 `PreprocessorDirective` 词法单元，区域提取器据此置
`CSERegion::hasDirectives` 供 csegen/sweep 使用，`optimizeRegion` 则从 lexer
token 流判定并透传，计入 `skipped-unsupported`。
`#` 在注释/字符串里是普通文本。夹具级支持面与缺口见 `tests/README.md`。

### IR 工具函数

- **`stmt_walk.h`**：`forEachExpr(stmt, visit, includeLvalue=true)` 遍历**语句拥有
  的表达式槽位**；`forEachExprDeep` 含嵌套语句。新增语句种类或槽位只改这里。
  `includeLvalue=false` 只给 `replaceRefsInStmt` 用：它自行重建索引，不能把整个
  store 目标换成临时量；`CSEPass` 使用默认的 `true`。
- **`location.h`**：`locationRoot`/`locationOf`、`collectReadNames`/
  `countReadNames`、`collectWriteLocations`、`LocationSet`/`mayAlias`/`AliasInfo`。
  `AliasInfo::writtenBy` 给出一条语句的写集，`isAliasedReferent` 判断某名是否为
  某引用的 referent，`writeAffectsRead` 是写集闭包的镜像。
- **`ir_utils.h`**：`substitute`、`foldConst`、`rebuildWithOperands`（按种类重建，
  保留 `++`/`--` 拼写与 cast/conditional）。
- **`analysis/purity.h`**：`hasObservableEffect`、`isReferentiallyTransparent`、
  `isSpeculatable`、`isEffectFreeLvalue`、`isCheapShareableValue`——纯度问题的
  唯一判定处，不要在 pass 里写局部变体。

## 已知局限

| 局限 | 说明 | 影响 |
|------|------|------|
| **乘法结合律受授权门控** | `AlgebraicSimplify::normalizeProduct` 在 `assumeNumericCommutative`/`assumeNumericAssociative`/`allowFpReassoc` 下把任意乘法因子按左结合重建（`a*(b*c)` → `a*b*c`）；`-s` 保留括号。`ExprRecombine` 仍只做常量因子提取 | 默认档的乘法结合是授权的数值变化；不是“仅加法” |
| **类型系统不完整** | 类型用字符串表示 | 不支持类型检查、模板实例化、类型推导 |
| **区域内无错误恢复** | 区域解析失败时整块跳过、原样输出，退出码区分全部成功 / 部分跳过 / 全失败 | 一个区域内只报第一个错误；跨区域已能继续 |
| **仅处理标记区域** | 只解析 `//@cse` 标记的代码 | 无法跨区域优化 |
| **作用域只覆盖本区域** | alpha-rename 处理本函数内的遮蔽；构建前会预扫描并 reserve 函数中出现的全部标识符，因此生成名不会再与稍后读到的外部名撞节点 | 工具仍看不到 region 之外的声明与类型；外部类型别名需要 `optimizeFile` 的文件级扫描，直接调 `optimizeRegion` 时未知拼写按保守别名类处理 |
| **数组复合赋值未展开** | `a[i] += x` 保留为 `AssignIR::compoundOp`，未展开为 `a[i] = a[i] + x` | 需要显式读写 lvalue 的重写不会作用于它；求值次数不变 |
| **无通用 constexpr** | 仅模式匹配已知 lattice | 其他 constexpr 调用仍不透明 |
| **写集合只看 lvalue 的根** | `collectWriteLocations` 对元素/成员写只记根变量名 | 不同私有局部根仍按名视为不别名；在 `!noAlias` 下，可别名/未知根之间的写会保守地互相干扰（`AliasInfo::writeAffectsRead`），因此不会跨引用参数共享 |
| **写集合不含声明** | `VarDecl` 不计入写集合 | 名字遮蔽已做 alpha-rename，故不会与旧绑定混淆；新增读写分析时注意这一点 |
| **break/continue 阻断展开** | 循环体内出现属于本循环的 `break`/`continue` 时不展开该循环 | 该循环体不参与跨语句 CSE（正确性优先）；`break;`/`continue;` 以「名为 `break`/`continue` 的裸变量表达式语句」形式到达 IR |
| **FLOP 口径是「按引用次数」** | `cost_model` 按每个使用点（引用次数）计费，而非 DAG 唯一节点数；物化临时只算其定义一次（`totalNodes` 仍为唯一节点数） | 近似生成代码的开销：DAG 已哈希去重，而 codegen 在每个使用点重印未物化的节点 |
| **常量文本不进身份** | `numText` / `symbol` 不是节点身份的一部分 | 同一个常量节点只有一份拼写，可能被算术位置与下标位置共用；下标由 codegen 保证整型 |
| **`if`/`else` 体内不做跨语句 CSE** | `nested` 是一个布尔标记：节点只要在条件执行里出现过就整体排除 | 过度保守而非不安全：`if (n>0) { t=a*b; u=a*b; }` 完全不提取；改成支配树即可放开（暂不实施，重启条件见本节末） |
| **CSE 提取仍有超线性项** | 不再每轮重扫全部语句或重算写集；维护增量 node→statement 索引，只重算受影响语句。仍逐个提取，索引移位/候选重建在最坏情况下超线性；节点池增长另有 `初始节点 + 65536` 的上限，超限停止提取（区域仍按已完成的共享输出） | 完整单遍化可独立进行，判据仍是 FLOP 与数值校验不变；具体性能数字需连同机器与命令一起重测 |
| **解析深度上限 512** | 表达式与语句嵌套超过 512 层报 `CSE-PARSE-DEPTH` 并透传区域；一元、赋值链、嵌套块、无花括号 if 都计数；左结合二元链在循环中构建，按**构建后的 AST 深度**检查（超限时先迭代释放该树再抛出，避免递归析构爆栈） | 防的是栈溢出崩溃；真实内核远低于此；60k 项平坦表达式属于超限 |
| **展开预算** | 每个函数在每个 pass 后按 `ExpansionBudget` 饱和测量展开引用数（65536）、最大 DAG 深度（4096）、语句数（65536）与节点池（262144）；任一超限则整个区域透传、计入 skipped-unsupported，并带 `CSE-REGION-BUDGET` 诊断。预算由 `OptimizeOptions::budget` 提供，默认值面向真实内核，调用方可调低 | 防的是 pass 创造的指数展开；超限是合法 no-op（退出 0），不是 miscompile |
| **LICM 范围有限** | 只处理直接位于 Block 的循环（单语句循环体可用父 Block 作前导块）；循环含不纯调用时写集为通配，整个循环不提升；ValueProp 之后新暴露的不变量不会二次提升；不区分使用次数，循环可能零次执行时纯不变量仍会被提升 | 保守而非不安全；需要更大收益时再做二次提升/收益判断 |

以下改造暂不实施：B1 支配树（放开 `if` 体内 CSE）、C2 变量版本化（消除按名驻留 +
写集补偿层）、E1 region 外声明扫描、E2 `AssignIR` 双表示统一、P2-7
`IRBuilder::buildExpr`/`buildValue` 双路径合并。它们要么提升能力、要么只带来整洁收益，都没有正确性增量，而回归面集中在核心
pass。重启条件：B1 需要真实内核因 `if` 体内 CSE 缺失而收益可见；C2 需要「忘记查
写集」类缺陷再现成模式；E1 需要当前的读/写外部名登记再暴露新缺口；P2-7 需要两条
镜像路径出现行为漂移（目前靠孪生测试兜住，合并必须带向量开启档逐位不变的验证）。
CSE 的增量索引（C1 的前半）已落地；完整单遍化可独立进行，判据是 FLOP 与数值校验不变。

## 未来优化方向

### 高优先级

| 方向 | 描述 | 状态 |
|------|------|------|
| **LICM 扩展** | 单语句循环体已覆盖；可扩展为 ValueProp 后的第二次 LICM，并按使用次数/循环是否必然执行做收益判断 | 待实现 |

### 中优先级

| 方向 | 描述 | 状态 |
|------|------|------|
| **通用 constexpr 求值** | 解析 constexpr 数组/函数，不依赖硬编码表 | 待实现 |
| **乘法一般结合律** | `(a*b)*c` 与 `a*(b*c)` 在授权档视为等价（`normalizeProduct`）；`-s` 保留括号 | 已实现（受 `assumeNumeric*` + `allowFpReassoc` 门控） |
| **CounterProp 失效细化** | `updateKnown`/`entrySeedFor` 遇到任何 wildcard 写集就清空整个计数器表；可细化为只失效「实际被写」的计数器 | 待实现（性能优化） |

### 低优先级

| 方向 | 描述 | 状态 |
|------|------|------|
| **错误恢复** | 遇到 `;` 或 `}` 时同步，继续解析 | 待实现 |
| **CFG 支持** | 支持 break/continue/goto | 待实现 |
| **效果签名覆盖全部调用** | `analysis/effects.h` 只统计不纯调用与 inc/dec，所以“把有副作用的调用误判为纯”在 `--verify` 下不可见；分类边界（qualified builtin / bare / member / 注册表）由 `verify_call_purity` 钉住，但注册表本身是 ground truth，错误注册在 IR 里没有独立证据 | 部分实现 |
| **效果签名不含 store** | store 不进入 `--verify` 的签名；值位置赋值表达式已在 build 期拒绝，语句级 store 的复制仍无独立 oracle | 部分实现 |
| **DCE 的私有存储假设** | `PrivateLocal` 只表示“无其它根可达”，DCE 另外假设赋值是平凡的；带副作用 `operator=` 的类类型仍可能被当死存储删除。类类型**声明**的删除已由 `VarDeclIR::triviallyDeletable` 拦下（构造/析构不删），但赋值仍按平凡 `operator=` 处理 | 已知局限；`ir/alias_class.h` 已写明 |

## 成本模型与实测

成本模型按**标量 FLOP、向量按 lane 加权**计算：向量算子的代价为其 lane 数，
向量点积为 `2d-1`，纯 helper/intrinsic 调用由 FreeLB 插件按名给定代价
（`getnorm2 -> 2d-1` 等），未知调用与无法解析的循环会被显式计数
（`unmodeledCalls` / `unknownLoops`）。子表达式按**引用次数**计费：每个使用点
一次，物化临时只算其定义一次（`totalNodes` 仍是唯一节点数）；循环体按执行次数
缩放（三角 `for (b=a; b<d; ++b)` 嵌套精确计数）。计数循环的 start/bound 都必须
精确求值为有限整数：`i = 2.5`、`i < 4.5`、依赖变量且求值不精确的 bound 会被计入
`unknownLoops` 并按一次迭代给下界，而不是静默截断。`1e16` 是有限整数但超过枚举上限
（`kMaxEnum`），同样标为 unknown。规则与实现见
`src/analysis/cost_model.h` 与 `docs/cost_model_redesign.md`。

### D3Q19 equilibrium 夹具

`./bin/cse tests/fixtures/equilibrium_d3q19.cpp -c`：

| 版本 | FLOPs |
|------|:-----:|
| 原始循环版（Before） | 323 |
| **CSE 工具输出（After）** | **84** |

工具输出相对原始循环版节省 239 flops（74.0%）。

### FreeLB 真实头文件

`csegen --cost` 与生成 `.ur.h` 使用同一条管线（per-struct `lowerVectors`，以及随之
注入的 `CounterPropPass`；不启用 `ExprRecombine`），因此数值与生成代码一致：

```
./bin/csegen --cost --lattice D2Q9 --lattice D3Q19 \
    ~/FreeLB/src/lbm/<name>.h /tmp/<name>.ur.h
```

| 头文件 | lattice | Before | After | Saved | vector-ops |
|--------|:-------:|:------:|:-----:|:-----:|:----------:|
| `moment.h` | D2Q9 | 772 | 358 | 53.6% | 0→0 |
| `moment.h` | D3Q19 | 2081 | 787 | 62.2% | 0→0 |
| `equilibrium.h` | D2Q9 | 138 | 45 | 67.4% | 9→0 |
| `equilibrium.h` | D3Q19 | 328 | 91 | 72.3% | 19→0 |
| `force.h` | D2Q9 | 396 | 150 | 62.1% | 0→0 |
| `force.h` | D3Q19 | 1482 | 353 | 76.2% | 0→0 |

## 构建

仓库产出核心静态库/动态库、FreeLB 插件静态库与两个可执行文件：

```
bin/
├── libcse.a          # 核心库（仅 src/ 对象）
├── libcse.so         # 核心库（仅 src/ 对象）
├── libcse_freelb.a   # FreeLB 插件（仅 plugins/freelb/ 对象）
├── cse               # CSE CLI（FreeLB profile；静态链接核心库 + 插件库）
└── csegen            # FreeLB .ur.h 生成器（静态链接核心库 + 插件库）
```

两个入口分别在 `plugins/freelb/cse_main.cpp` 与 `plugins/freelb/ur_emit_main.cpp`。
核心库由 `src/` 的 `.cpp` 组成，`libcse_freelb.a` 由 `plugins/freelb/` 下除两个
入口外的 `.cpp` 组成；`cse`/`csegen` 静态链接两者。`make install` 把核心头文件
按 `src/` 的目录结构装到 `$(PREFIX)/include/cse/`，消费方用
`-I$(PREFIX)/include/cse` 即可包含 `ir/ir_module.h` 等；插件库与插件头文件不安装，
FreeLB 集成通过随附的两个可执行文件。

```bash
make          # 构建核心静态/动态库、插件库与 bin/cse、bin/csegen
make test     # 自动构建后运行回归（tests/run_tests.sh）
make sanitize # ASan/UBSan 下重建并跑同一脚本
make release  # OPT=-O2 重新构建
make install PREFIX=/usr/local DESTDIR=  # 安装 cse/csegen、核心库、include/cse、cse-config、cse.pc
make clean    # 清理

./bin/cse input.cpp -c         # 分析 FLOP 成本（--json 输出 JSON）
./bin/cse input.cpp -r         # 优化文件，启用表达式重组
./bin/cse input.cpp -s         # 保守模式（不启用不安全的代数规则）
./bin/cse input.cpp -v         # 打印每个 pass（stderr）
./bin/cse -h                   # 全部选项
./bin/csegen tests/csegen/moment.h /tmp/moment.ur.h   # 生成 .ur.h
```

`csegen <input.h> <output.h>` 的输入 basename 必须是 `moment` / `equilibrium` /
`force` 之一，它决定 include 路径与 namespace。`//@cse` 区域内的 `namespace` 与
未建模的顶层构造会被明确拒绝（特化必须直接标记在 struct 上）；未知 `--lattice`、
零结构体/零特化同样以非零退出且不写输出文件。覆盖率中的特化数等于实际发射数。

## 测试

夹具、校验器与阶段判据的权威清单见 `tests/README.md`；`make test` 运行
`tests/run_tests.sh`，`make sanitize` 在 ASan/UBSan 下重跑；UBSan 是 hard error
（`-fno-sanitize-recover`），不会以“只打印 runtime error”的方式通过。
