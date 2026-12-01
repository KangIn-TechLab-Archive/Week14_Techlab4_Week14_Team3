#pragma once

#include "Core/Types.h"

struct FNavQueryFilterReference;

namespace NavigationEditorWidgets
{
	bool DrawAreaPicker(const char* Label, int32& AreaId);
	bool DrawFilterPicker(const char* Label, FNavQueryFilterReference& Filter);
}
