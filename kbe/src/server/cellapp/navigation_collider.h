#ifndef KBE_NAVIGATION_COLLIDER_H
#define KBE_NAVIGATION_COLLIDER_H

#include "common/memorystream.h"
#include <algorithm>
#include <cmath>

namespace KBEngine {

// 只跨 Cell 传配置；各 Cell 的 TileCache 注册始终在本地维护。
struct NavigationCollider
{
	enum Mode : uint8 { None, BlockBox, BlockCylinder, Avoid };
	static constexpr float MAX_AVOID_RADIUS = 5.f;
	Mode mode = None;
	float width = 0.f;
	float height = 0.f;
	float depth = 0.f;
	uint64 geometryRevision = 0;

	bool blocks() const { return mode == BlockBox || mode == BlockCylinder; }
	float boundaryRange() const
	{
		if (mode == BlockBox)
			return 0.7075f * std::max(width, depth);
		if (mode == BlockCylinder)
			return width;
		return mode == Avoid ? width + MAX_AVOID_RADIUS : 0.f;
	}
	bool operator==(const NavigationCollider& other) const
	{
		return mode == other.mode && width == other.width && height == other.height && depth == other.depth &&
			geometryRevision == other.geometryRevision;
	}
	bool valid() const
	{
		return mode == None || (std::isfinite(width) && width > 0.f && std::isfinite(height) && height > 0.f &&
			(mode == BlockBox ? std::isfinite(depth) && depth > 0.f :
				mode == BlockCylinder || (mode == Avoid && width <= MAX_AVOID_RADIUS)));
	}
	void write(MemoryStream& stream) const
	{
		stream << static_cast<uint8>(mode);
		if (mode != None)
			stream << width << height;
		if (mode == BlockBox)
			stream << depth;
		if (blocks())
			stream << geometryRevision;
	}
	bool read(MemoryStream& stream)
	{
		uint8 value;
		stream >> value;
		*this = {};
		mode = static_cast<Mode>(value);
		if (mode > Avoid)
			return false;
		if (mode != None)
			stream >> width >> height;
		if (mode == BlockBox)
			stream >> depth;
		if (blocks())
			stream >> geometryRevision;
		return valid();
	}
};

}
#endif
