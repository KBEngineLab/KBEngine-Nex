#pragma once

#include <Iphlpapi.h>
#include <memory>

namespace KBEngine {

// GetAdaptersInfo 返回的链表指向同一块缓冲区，遍历结束前由调用方持有整块内存。
inline std::unique_ptr<IP_ADAPTER_INFO[]> getWindowsAdapters()
{
	ULONG size = 0;
	if (::GetAdaptersInfo(nullptr, &size) != ERROR_BUFFER_OVERFLOW || size == 0)
		return nullptr;

	const auto count = 1 + (size - 1) / sizeof(IP_ADAPTER_INFO);
	auto adapters = std::make_unique<IP_ADAPTER_INFO[]>(count);
	if (::GetAdaptersInfo(adapters.get(), &size) != ERROR_SUCCESS)
		return nullptr;

	return adapters;
}

}
