#pragma once

#include <atomic>
#include "common/platform.h"

namespace KBEngine
{
namespace RuntimeHealth
{
// 进程级累计，跨网络线程和脚本线程只要求读数原子性。正常收发路径不增加计数开销。
inline std::atomic<uint64> unknownMessages{0};
inline std::atomic<uint64> sendBackpressure{0};
inline std::atomic<uint64> sendFailures{0};
inline std::atomic<uint64> pythonExceptions{0};
}
}
