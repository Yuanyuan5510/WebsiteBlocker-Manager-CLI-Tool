#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace wbm {
namespace run {

// 创建匿名 Job：KILL_ON_JOB_CLOSE + DIE_ON_UNHANDLED_EXCEPTION
// 失败返回 nullptr（调用方上报 5001）
HANDLE createModuleJob();

// 宿主自身是否已被放入某个 Job（Win8+ 支持嵌套，Win7 不行）
bool hostInJob();

} // namespace run
} // namespace wbm
