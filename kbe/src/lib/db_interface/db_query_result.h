#pragma once

#include "common/memorystream.h"
#include <limits>
#include <optional>
#include <string_view>

namespace KBEngine {
namespace DBQueryResult {

// SQL NULL 不占用正文。保留一个超过流容量的长度，零长度仍表示空字节串。
constexpr ArraySize nullCellLength = std::numeric_limits<ArraySize>::max();
static_assert(nullCellLength > MemoryStream::MAX_SIZE);

// 视图只在原始回包未修改时有效，接收方立即将其复制到 Python bytes。
inline std::optional<std::string_view> readCell(MemoryStream& stream)
{
	const auto length = stream.read<ArraySize>();
	if (length == nullCellLength)
		return std::nullopt;

	const auto offset = stream.rpos();
	stream.read_skip(length);
	return std::string_view(reinterpret_cast<const char*>(stream.data() + offset), length);
}

}
}
