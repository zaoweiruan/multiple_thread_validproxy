#pragma once

// ---------------------------------------------------------------------------
// AutoStepKind — 自动任务步骤类型 + 步骤状态（纯类型，可被纯函数单测复用）
//
// 这两个枚举原先定义在 AutoTaskManager.h；该头文件依赖 sqlite3 / ConfigReader /
// SubitemUpdaterV2，纯函数单测无法轻量链接。2026-12-01 子任务报告改动把它们
// 移到本头文件，AutoTaskManager.h 用 using 别名保持旧名字可用（源码零改动）。
// ---------------------------------------------------------------------------

namespace task {

// 自动任务步骤类型（与 config.auto_task.steps 的映射一致）。
enum class AutoStepKind {
    UPDATE_ALL,
    TEST_ALL,
    DEDUP,
    SYNC,
    EXPORT,
    RESOLVE_REGION
};

// 步骤状态机：PENDING → RUNNING → COMPLETED / FAILED / CANCELLED。
enum class AutoStepStatus {
    PENDING,
    RUNNING,
    COMPLETED,
    FAILED,
    CANCELLED
};

} // namespace task
