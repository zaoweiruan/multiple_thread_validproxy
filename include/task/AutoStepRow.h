#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "task/AutoStepKind.h"
#include "task/ReportSection.h"
#include "task/TaskType.h"

namespace task {

// ── 映射表（2026-12-01 从 AppController 的 static 函数迁出） ────────────────
// type / status 是纯映射，抽成纯函数后可由 TaskAutoStepReportsTest 直接覆盖。
// 显示名（中文步骤名）依赖 i18n，仍留在 AppController 的 UI 层，作为
// displayName 参数传入 makeAutoStepHandle（Spec §6）。
TaskType autoStepTaskType(AutoStepKind kind);
TaskStatus autoStepTaskStatus(AutoStepStatus status);

// 构造一条自动任务子步骤的监控行。
//
// stepIndex 是 **0 基**（`steps` 循环下标）；内部 +1 后用于：
//   taskId    = "auto-<i+1>-<stepName>"      （列 0 的显示 id，跨运行不变）
//   reportKey = "<parent>-step-<i+1>"        （报告标识，跨运行唯一）
// createdAt 仅在步骤已启动（steadyStartedAt 非空）时填写；否则留空，由
// TaskQueue::setChildTasks 回填父任务 startedAt（单一责任人，Spec R4）。
TaskHandle makeAutoStepHandle(std::size_t stepIndex,
                              const std::string& stepName,
                              const char* displayName,
                              TaskType type,
                              TaskStatus status,
                              const std::string& steadyStartedAt,
                              const std::string& steadyCompletedAt,
                              const std::string& parentTaskId);

// 由父行的子行清单构造组合报告的分节清单（Spec R6）。
// 标签形如 `subtask 2/4 [PENDING]: auto-2-test_all`：
//   k = 显示 id 中 `auto-<k>-` 的序号（解析失败回退为行位置 + 1）
//   n = 子行条数（= 该次配置的步骤数）
// 按 reportKey 升序（= 步骤序）；空清单返回空。
std::vector<ReportSectionRef> buildAutoTaskReportSections(const std::vector<TaskHandle>& childRows);

} // namespace task
