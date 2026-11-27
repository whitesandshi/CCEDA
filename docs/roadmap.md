# CCEDA 演进路线图（短期改进与中长期拓展规划）

本文档基于对 CCEDA 当前架构与代码实现的全面审视制定，明确划分**下一步短期可落地工作**与**中长期未来拓展方向**。具体执行任务清单同步维护在 [`tasks/todo.md`](../tasks/todo.md) 与 [`tasks/plan.md`](../tasks/plan.md) 中。

---

## 一、架构基线与方向确认

CCEDA 当前确立的核心架构方向保持不变：
- **产品定位**：面向芯片封装尺度（Chip-Package Scale）的求解器中立 3D 几何检查、修复与网格前处理桌面工作台。
- **核心边界**：
  - `src/domain` 保持纯标准 C++ 零外部依赖（不依赖 Qt、OCCT、Gmsh 或平台句柄）；
  - OCCT 严格封装在 `src/geometry` 与 `src/visualization` 适配器边界内；
  - 网格剖分后端严格运行在独立 Worker 进程与版本化协议（[`docs/spec/04-meshing-protocol.md`](spec/04-meshing-protocol.md)）之后；
  - 网格结果严格绑定单调递增的 `GeometryRevision` 与 `MeshRevision`。

当前阶段的主要矛盾已从“跑通基础闭环”转向**百万级网格与大装配体下的性能扩展性**、**脱离 Gmsh CLI 黑盒限制**以及**补齐下游求解器所需的边界关联能力**。

---

## 二、下一步工作（短期可落地改进）

以下六项工作无需长周期算法预研，均可在现有架构边界内渐进落地，按投入产出比排序推进：

### 1. 构建与调试体验优化（`RelWithDebInfo` 与配置解耦）
- **开启符号调试支持**：在 `CMakeLists.txt` 与 `CMakePresets.json` 中除 `Release` 外开放 `RelWithDebInfo` 配置。Windows MSVC 下 `RelWithDebInfo` 同样链接 `/MD` Release CRT，与现有 Release 版 OCCT 8.0.0 / Qt 6.8.3 动态库完全二进制兼容，同时生成 `.pdb` 符号支持 Visual Studio 断点单步调试与崩溃调用栈定位。
- **本地路径解耦**：保留现有默认缓存路径的同时，支持通过环境变量或 `CMakeUserPresets.json` 覆盖 `Qt`、`OCCT`、`Gmsh` 路径。
- **规范文档同步**：更新 [`docs/spec/00-prd.md`](spec/00-prd.md) 与 [`docs/spec/05-manual-acceptance.md`](spec/05-manual-acceptance.md) 中已滞后的早期描述（如自动化 CTest 测试套件、Binary MSH 4.1 导出、历史与着色状态持久化）。

### 2. `MeshModel` 内存布局压缩与验证/质量热路径提速
- **消除千万级小字符串堆分配**：将 `domain::MeshModel` 中逐节点（`MeshNode`）与逐单元（`MeshElement`）持有的 `std::string geometryId` 替换为紧凑的字符串驻留表索引（如 `uint32_t` 索引指向 `MeshModel::geometryIds`），大幅降低 300万~1000万四面体规模下的内存占用与缓存未命中。
- **清理验证循环热路径开销**：移除 `domain::validateMeshModel`（`src/domain/MeshModel.cpp`）单元循环内部逐次构造局部 `std::unordered_set<MeshNodeId>` 的开销，改为 3~4 节点内联直接比较，并对稠密 ID 采用紧凑查找结构。
- **复用已计算的质量指标**：在视口质量着色与阈值/预设切换时（`OccMeshTriangulation`），直接复用 `AcceptedMeshQuality` 已缓存的逐单元指标数据按阈值分桶，避免每次调整着色阈值都对全量四面体重算二面角与 Scaled Jacobian。

### 3. 大装配体 CAD 导入、懒加载模型树与几何对检查提速
- **精简导入期子拓扑检查**：优化 `OccXcafHelpers.cpp`，避免对每个 `Face`、`Wire`、`Edge`、`Vertex` 重复单独调用 `BRepCheck_Analyzer` 和多次 `TopExp::MapShapes`，改为由 `Part`/`Solid` 级检查及单遍拓扑映射统一派生，解决 10 万面级封装 STEP 导入卡顿问题。
- **模型树按需懒加载与 `O(1)` 拾取索引**：将 `MainWindow::populateModel` 全量预建 `QStandardItem` 及 `model_->match(..., Qt::MatchRecursive)` 递归线性搜索，升级为自定义 `QAbstractItemModel`（展开节点时按需加载子拓扑）配合 `GeometryId -> QModelIndex` 哈希索引。
- **多体接触与重叠检查加速**：优化 `OccGeometryValidationService::checkSolidPairs`，在阵列焊球/多体封装场景下先做高效空间粗筛与共享拓扑/共面接触快速判定，避免对所有正常接触界面逐对串行调用重型布尔交 `BRepAlgoAPI_Common`。

### 4. Worker 接入 Gmsh SDK、精确拓扑溯源与真正的独立体剖分
- **在 Worker 进程内链接 Gmsh SDK**：使用 `ENABLE_BUILD_LIB=ON` / `ENABLE_BUILD_SHARED=ON` 编译本地 Gmsh，**仅在隔离进程 `cceda_gmsh_worker` 内部链接 Gmsh C/C++ API**（严格保持主进程与 `domain` 不依赖 Gmsh）。
- **消除 ASCII `.msh` 中转与包围盒猜映射**：用 Gmsh SDK 内存模型与 `dimTag` 精确实体溯源替代现有的 CLI 调用、多遍 ASCII `.msh` 文本扫描以及 `1e-6 mm` 容差 AABB 包围盒匹配（`resolveGeometryMapMapping`），彻底解决芯片封装中嵌套腔体、同心包覆体或相同外包围盒结构无法唯一匹配 Volume 的结构性缺陷。
- **落实真正的 `IndependentSolids` 故障隔离**：按 [`04-meshing-protocol.md`](spec/04-meshing-protocol.md) 第 10 节契约逐 Solid 隔离执行剖分，单个问题 Solid 失败时精确报告其 `GeometryId`，不拖垮其余正常 Solid 的剖分与诊断。

### 5. Face 级几何关联与边界面 Physical Groups 导出
- **打通面级关联链路**：在 Worker 生成、`MeshModel`、`meshbin` 编解码及 `.cceda` 持久化中完整保留边界面/交界面 `Triangle3` 单元到源 CAD `Face` `GeometryId` 的稳定关联。
- **导出求解器可用边界面分组**：扩展 `GmshMsh41MeshExporter`，支持输出确定性的 2D Surface Physical Groups，满足下游热、力、电磁求解器在芯片发热面、散热焊盘、端口面与材料交界面上施加边界条件的刚需。

### 6. 超大源文件模块化拆分
- 将职责过载的单文件（`GmshExecutableWorker.cpp`、`MeshingJobController.cpp`、`ProjectPackage.cpp`）按协议消息编解码、作业状态机、产物完整性校验、归档资源读写拆分为职责单一的内部编译单元，保持公开接口与现有 39 项测试全部通过。

---

## 三、未来考虑拓展的内容（中长期规划）

以下方向作为后续版本演进与核心技术储备，不阻塞短期工程闭环：

### 1. 芯片封装专属高级前处理能力
- **局部网格尺寸场控制（`MeshConstraint`）**：支持按 Solid / Face 指定目标尺寸、曲率加密、窄缝/间隙过渡尺寸场控制。
- **用户自定义命名组（Named Physical Groups）**：支持用户创建并持久化材料域（Volume）与边界条件面（Surface）命名组，在几何微调修复后尽可能通过历史映射自动继承。
- **薄层混合单元与二阶单元扩展**：将 `MeshModel` 与 `meshbin` 升级为 CSR 变长节点连接存储，扩展支持三棱柱（`Prism6`）、六面体（`Hex8`）、四边形（`Quad4`）及二阶四面体（`Tet10`），高效处理封装基板、钝化层、铜走线等 `1000:1` 高纵横比薄层结构。
- **多求解器导出生态**：在 `IMeshExporter` 端口下扩展 VTK/VTU（ParaView 可视化）、CalculiX/Abaqus（`.inp`）、ANSYS 等格式导出器。

### 2. 宽松开源许可证剖分后端（面向闭源商业化分发 `LIC-002`）
- 依托现有的 `MeshingWorker` 进程协议边界，可评估引入基于 **Netgen（LGPL v2.1）** 与 **MMG（LGPL v3）** 的可选 Worker 后端，在不触发 GPL 传染的前提下提供通用 3D CAD 剖分与各向异性重剖分能力。

### 3. 自研网格剖分与优化内核路线（`cceda_native_worker`）
不追求从零重复造一个通用 3D B-Rep 剖分器去替代成熟库，而是利用 CCEDA 现成的可视化、质量评估与坏单元定位工作台作为调试底座，与现有 `learning/delaunay-2d` 衔接，分阶段自研高价值专用模块：

1. **阶段 A — 计算几何基础内核演进（基于 `learning/delaunay-2d`）**
   - 引入 Shewchuk 自适应精确几何谓词（`orient2d` / `incircle` / `orient3d` / `insphere`）与符号扰动，解决正交阵列/共圆共球退化问题；
   - 演进半边/DCEL 拓扑结构，实现 **2D 约束 Delaunay 三角剖分（2D CDT）** 与平面直线图（PSLG）多区域布尔叠加印记。
2. **阶段 B — 自研 3D 网格质量优化器（最快产生产品价值）**
   - 新增 `cceda_native_worker` 后端，直接消费合法的 `MeshModel` 四面体网格；
   - 实现基于 Scaled Jacobian / 二面角能量的内部节点光顺与 3D 局部拓扑翻转（2-3 / 3-2 Bistellar Flips），直接接入工作台现有的 `Optimize Mesh` 与质量回滚门禁。
3. **阶段 C — 面向芯片封装的 2.5D 层叠/扫掠专用剖分器（核心差异化壁垒）**
   - 针对基板、Interposer、叠层芯片与 PCB 等典型层状封装几何，提取各层水平投影截面做统一共形 2D CDT 印记剖分，再沿层厚方向拉伸生成共形三棱柱（`Prism6`）或严格共形切分四面体；
   - 规避通用 3D 边界恢复（Schönhardt 多面体）黑洞，在极薄层封装模型上实现比通用各向同性 3D 剖分更高的速度、单元质量与层数可控性。
4. **阶段 D — 通用 3D B-Rep 曲面与体剖分探索（远期研究课题）**
   - 待精确谓词、参数曲面离散、2.5D 剖分与 3D 局部拓扑翻转成熟后，再视需求探索通用 3D 推进波前/约束 Delaunay 边界恢复与 3D Sliver 消除。
