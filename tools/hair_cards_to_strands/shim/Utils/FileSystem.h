// The parts of src/Utils/FileSystem.h and of the plugin's log that src/Features/HairStrands' engine-free
// files use, for tools that build them alone.
#pragma once

#include <cstdio>
#include <filesystem>
#include <format>

namespace Util::PathHelpers
{
	inline std::filesystem::path GetDataPath() { return "Data"; }
	inline std::filesystem::path GetCommunityShaderPath() { return "Data/SKSE/Plugins/CommunityShaders"; }
}

namespace logger
{
	template <class... Args>
	void info(std::format_string<Args...> a_format, Args&&... a_args)
	{
		std::puts(std::format(a_format, std::forward<Args>(a_args)...).c_str());
	}
	template <class... Args>
	void warn(std::format_string<Args...> a_format, Args&&... a_args)
	{
		info(a_format, std::forward<Args>(a_args)...);
	}
	template <class... Args>
	void error(std::format_string<Args...> a_format, Args&&... a_args)
	{
		info(a_format, std::forward<Args>(a_args)...);
	}
}
