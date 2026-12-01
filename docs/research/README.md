# CCEDA 商业软件对标与深度调研索引

本目录用于沉淀 CCEDA 演进过程中面向商业 CAE/EDA 前处理软件的 `deep-research` 调研报告，避免仅凭局部经验设计产品门禁、交互范式与核心算法，并将决策依据与 `tasks/todo.md` 双向关联。

---

## 触发规范与对标基线（与 `AGENTS.md` 同步）

1. **分级触发**：
   - **触发**：新增产品功能/需求、交互与验证门禁范式调整、非平凡算法选型、P0 级架构/性能改造。
   - **跳过**：孤立代码缺陷、Profiler 已明确指向的局部热点修复、文案/样式微调。
2. **混合分层对标**：
   - **通用 CAD 几何检查、修复与网格前处理**：优先对标 `Ansys Meshing / SpaceClaim`、`BETA CAE ANSA`、`Altair HyperMesh`、`COMSOL`、`Coreform Cubit`，并结合 `OCCT / Gmsh / Netgen / MMG / Salome` 评估可行性。
   - **芯片封装、薄层互连与电热多物理场专项**：优先对标 `Ansys Icepak / HFSS / SIwave`、`Cadence Celsius / Clarity`、`Siemens Simcenter Flotherm`。
3. **执行确认**：命中触发条件时，先向用户提出**一句话调研目标**，经确认后再启动 `deep-research`。
4. **成果沉淀**：每份报告保存为 `docs/research/<topic>.md`，登记到下表，并在 `tasks/todo.md` 对应条目旁附上链接。

---

## 调研报告索引

| 主题 | 文档 | 关联 `tasks/todo.md` 条目 | 日期 | 状态 |
| :--- | :--- | :--- | :--- | :--- |
| 第 11 节 3 项 P0 议题：独立多体干涉门禁、默认网格质量预设与局部修复拓扑 ID 保持 | [`p0-meshing-gate-quality-presets-and-persistent-ids.md`](p0-meshing-gate-quality-presets-and-persistent-ids.md) | [`tasks/todo.md` §11 P0 (3 项)](../../tasks/todo.md#11-large-assembly-robustness-meshing-gate-quality-ux--performance) | 2026-12-01 | 已完成 |

---

## 标准报告模板（`docs/research/<topic>.md`）

```markdown
# <调研主题>

> **结论摘要（2 句话）**：<用 2 句话概括行业主流做法及对 CCEDA 最关键的架构/产品结论。>

- **调研日期**：YYYY-MM-DD
- **关联待办**：[`tasks/todo.md` 第 X 节](../../tasks/todo.md)
- **对标范围**：<列出本次实际检索的商业软件与一手文档/内核信源>

## 一、商业软件对标矩阵

| 软件 / 内核 | 核心机制 / 交互或算法策略 | 适用边界与优缺点 | 一手来源 |
| :--- | :--- | :--- | :--- |
| Ansys Meshing / SpaceClaim | ... | ... | [来源标题](https://...) |
| BETA CAE ANSA | ... | ... | [来源标题](https://...) |
| Altair HyperMesh | ... | ... | [来源标题](https://...) |
| COMSOL / Coreform Cubit | ... | ... | [来源标题](https://...) |

## 二、适配 CCEDA 的采纳与舍弃结论

结合 `AGENTS.md` 架构边界（`src/domain` 零依赖、`src/geometry` 与 `src/visualization` 隔离 OCCT、Worker 进程隔离 Gmsh）：

- **采纳方案**：
  1. ...
- **明确舍弃及原因**：
  1. ...

## 三、待办落地拆解

- [ ] 对应改动点与验证标准（同步回链至 `tasks/todo.md`）

## 四、未决问题与信息冲突

- <如实记录一手公开文档未披露的内部细节或各软件间策略差异>
```
