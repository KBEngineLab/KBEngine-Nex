#ifndef KBE_SERVER_CELL_RUN_LEASE_H
#define KBE_SERVER_CELL_RUN_LEASE_H

#include "common/common.h"

#if KBE_PLATFORM == PLATFORM_APPLE
#include <mach/mach_time.h>
#elif KBE_PLATFORM != PLATFORM_WIN32
#include <time.h>
#endif

#include <array>
#include <cstdlib>

namespace KBEngine::CellRecovery
{
inline uint64 leaseTime()
{
	// 进程或系统暂停期间也必须计时，否则恢复运行时可能继续使用旧授权。
#if KBE_PLATFORM == PLATFORM_WIN32
	return GetTickCount64();
#elif KBE_PLATFORM == PLATFORM_APPLE
	static const auto timebase = []
	{
		mach_timebase_info_data_t value{};
		if (mach_timebase_info(&value) != KERN_SUCCESS)
			std::abort();
		return value;
	}();
	return static_cast<uint64>(mach_continuous_time() *
		(static_cast<long double>(timebase.numer) / timebase.denom / 1000000));
#else
	timespec now{};
	if (clock_gettime(CLOCK_BOOTTIME, &now) != 0)
		std::abort();
	return uint64(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
#endif
}

constexpr uint64 LEASE_RENEW_MS = 1000;
// 分区模式允许短时调度停顿；管理器重新授权的安全窗口必须覆盖旧 Cell 的整个有效期。
constexpr uint64 CELL_LEASE_MS = 15000;
constexpr uint64 MANAGER_LEASE_MS = CELL_LEASE_MS + 2000;
static_assert(LEASE_RENEW_MS < CELL_LEASE_MS && CELL_LEASE_MS < MANAGER_LEASE_MS);

class CellRunLease
{
public:
	void start(uint64 session, uint64 now, bool partitioned)
	{
		session_ = session;
		// 非分区恢复由连接断开驱动。仍绑定原管理会话，但不因双方主线程暂时停顿而撤销授权。
		timed_ = partitioned;
		startupUntil_ = now + 30000;
		nextRequest_ = now;
	}

	uint64 session() const { return session_; }
	bool granted() const { return session_ && (!timed_ || deadline_ != 0); }
	bool expired(uint64 now) const { return session_ && timed_ && now >= (granted() ? deadline_ : startupUntil_); }

	uint64 request(uint64 now)
	{
		if (!timed_ || !session_ || expired(now) || now < nextRequest_ || (granted() && awaiting_))
			return 0;
		nextRequest_ = now + LEASE_RENEW_MS;
		awaiting_ = true;
		++sequence_;
		sentAt_[sequence_ % sentAt_.size()] = now;
		return sequence_;
	}

	bool acknowledge(uint64 session, uint64 sequence, uint64 now)
	{
		if (!awaiting_ || session != session_ || !sequence || sequence > sequence_ ||
			sequence_ - sequence >= sentAt_.size() || (granted() && sequence != sequence_) || expired(now))
			return false;
		// 启动时会重试首个请求，较早请求的回执仍可在原时限内生效。
		const auto sentAt = sentAt_[sequence % sentAt_.size()];
		if (now >= sentAt + CELL_LEASE_MS)
			return false;
		// 从发出请求起算，网络排队时间不能延长本进程的授权。
		deadline_ = sentAt + CELL_LEASE_MS;
		awaiting_ = false;
		return true;
	}

private:
	uint64 session_ = 0;
	bool timed_ = false;
	uint64 sequence_ = 0;
	uint64 nextRequest_ = 0;
	std::array<uint64, CELL_LEASE_MS / LEASE_RENEW_MS> sentAt_{};
	uint64 startupUntil_ = 0;
	uint64 deadline_ = 0;
	bool awaiting_ = false;
};

class ManagerRunLease
{
public:
	bool renew(uint64 sequence, uint64 now, bool acknowledged)
	{
		// 首次回执没到时，单向送达的请求不能一直延长旧进程的授权。
		if (sequence <= sequence_ || (sequence_ && (!acknowledged || !active(now))))
			return false;
		sequence_ = sequence;
		renewUntil_ = now + CELL_LEASE_MS;
		safeAfter_ = now + MANAGER_LEASE_MS;
		return true;
	}

	bool active(uint64 now) const { return now < renewUntil_; }
	bool granted() const { return sequence_ != 0; }
	bool replaceable(uint64 now) const { return now >= safeAfter_; }

private:
	uint64 sequence_ = 0;
	uint64 renewUntil_ = 0;
	uint64 safeAfter_ = 0;
};
}

#endif
