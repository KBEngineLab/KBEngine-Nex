#pragma once

#include "common/performance_probes.h"
#include "common/timestamp.h"
#include <utility>

namespace KBEngine
{
// 仅由 CellApp 事件线程更新。源端每次发起只统计一次，重发和目标端脚本回调不重复计数。
struct TransferMetrics
{
	uint64 attempts = 0;
	uint64 successes = 0;
	uint64 failures = 0;
	uint64 snapshotBytes = 0;
	uint64 elapsedMicros = 0;
};

class TransferMeasurement
{
public:
	TransferMeasurement() = default;
	TransferMeasurement(const TransferMeasurement&) = delete;
	TransferMeasurement(TransferMeasurement&& other) noexcept :
		metrics_(std::exchange(other.metrics_, nullptr)), started_(other.started_) {}

	// 清理过期、被拒绝或丢失对端的在途记录时也要闭合本次统计。
	~TransferMeasurement() { finish(false); }

	void begin(TransferMetrics& metrics, uint64 bytes = 0)
	{
		if (!g_performanceProbesEnabled)
			return;
		metrics_ = &metrics;
		started_ = timestamp();
		++metrics.attempts;
		metrics.snapshotBytes += bytes;
	}

	void sent(uint64 bytes)
	{
		if (metrics_)
			metrics_->snapshotBytes += bytes;
	}

	void finish(bool success)
	{
		if (!metrics_)
			return;
		if (success)
			++metrics_->successes;
		else
			++metrics_->failures;
		metrics_->elapsedMicros += static_cast<uint64>((timestamp() - started_) * 1e6 / stampsPerSecondD());
		metrics_ = nullptr;
	}

private:
	TransferMetrics* metrics_ = nullptr;
	uint64 started_ = 0;
};
}
