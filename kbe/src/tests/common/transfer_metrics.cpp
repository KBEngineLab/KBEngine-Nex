#include "server/cellapp/transfer_metrics.h"

#include <cstdlib>
#include <iostream>

int main()
{
	using namespace KBEngine;
	TransferMetrics metrics;
	g_performanceProbesEnabled = false;
	{
		TransferMeasurement disabled;
		disabled.begin(metrics, 128);
		disabled.sent(64);
		disabled.finish(true);
	}
	if (metrics.attempts || metrics.snapshotBytes || metrics.successes || metrics.failures || metrics.elapsedMicros)
		return EXIT_FAILURE;

	g_performanceProbesEnabled = true;
	{
		// 在途记录移入容器后只允许新所有者结算。迟到的重复响应不能改变结果。
		TransferMeasurement pending;
		pending.begin(metrics, 128);
		TransferMeasurement active(std::move(pending));
		pending.finish(false);
		active.sent(64);
		active.finish(true);
		active.finish(false);
	}
	if (metrics.attempts != 1 || metrics.snapshotBytes != 192 || metrics.successes != 1 || metrics.failures)
		return EXIT_FAILURE;

	{
		TransferMeasurement expired;
		expired.begin(metrics);
		TransferMeasurement rejected;
		rejected.begin(metrics, 8);
		rejected.finish(false);
	}
	if (metrics.attempts != 3 || metrics.snapshotBytes != 200 || metrics.successes != 1 || metrics.failures != 2)
		return EXIT_FAILURE;

	std::cout << "TRANSFER_METRICS_TEST_PASS" << std::endl;
	return EXIT_SUCCESS;
}
