#ifndef KBE_AOI_FILTER_H
#define KBE_AOI_FILTER_H

#include "common/common.h"
#include <algorithm>
#include <vector>

namespace KBEngine
{
class AOIFilter
{
public:
	using Types = std::vector<ENTITY_SCRIPT_UID>;

	AOIFilter() = default;
	explicit AOIFilter(Types types) : all_(false), types_(std::move(types))
	{
		std::sort(types_.begin(), types_.end());
		types_.erase(std::unique(types_.begin(), types_.end()), types_.end());
	}

	bool all() const { return all_; }
	const Types& types() const { return types_; }
	bool allows(ENTITY_SCRIPT_UID type) const
	{
		return all_ || std::binary_search(types_.begin(), types_.end(), type);
	}

	bool operator==(const AOIFilter& other) const
	{
		return all_ == other.all_ && types_ == other.types_;
	}

private:
	bool all_ = true;
	Types types_;
};
}

#endif
