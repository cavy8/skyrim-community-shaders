// Runs the background preparation (src/Features/HairStrands/Preparation.cpp) on hair files on disk.
//
//   prepare_check <folder> <threads> <index.txt> <parts.txt> <heads.txt>
//
// <folder> is a new one for the cache; index.txt says where the files are, each as <path relative to
// Data><tab><path>, lower case with backslashes first; parts.txt and heads.txt list hair part and NPC
// head files relative to Data, a part as <head part name><tab><path>. Prints what the run made and took, then checks that a second run finds
// everything prepared and that a run stopped early ends promptly. Built like nif_check, with
// Preparation.cpp, HairTexture.cpp and StrandStyle.cpp, and /I shim.
#include <chrono>
#include <cstdio>
#include <fstream>

#include <Psapi.h>

#include "Preparation.h"

using namespace Strands;

namespace
{
	std::vector<std::string> Lines(const char* a_path)
	{
		std::ifstream in(a_path);
		std::vector<std::string> lines;
		for (std::string line; std::getline(in, line);)
			if (!line.empty())
				lines.push_back(line);
		return lines;
	}

	double Seconds(std::chrono::steady_clock::time_point a_start) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - a_start).count(); }

	Preparation::Progress Wait(const Preparation& a_run)
	{
		while (a_run.GetProgress().running)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		return a_run.GetProgress();
	}

	void Print(const char* a_what, const Preparation::Progress& a_p, double a_seconds)
	{
		std::printf("%s: %u of %u files, %u hairs converted, %u known, %u failed, %.1f s\n", a_what, a_p.done, a_p.total, a_p.converted, a_p.known, a_p.failed, a_seconds);
	}
}

int main(int a_argc, char** a_argv)
{
	if (a_argc != 6)
		return 2;
	const std::filesystem::path folder = a_argv[1];
	const auto threads = static_cast<uint32_t>(std::atoi(a_argv[2]));
	std::unordered_map<std::string, std::string> index;
	for (const auto& line : Lines(a_argv[3]))
		index.emplace(line.substr(0, line.find('\t')), line.substr(line.find('\t') + 1));

	Preparation::Settings settings;
	settings.read = [&](const std::string& a_path, std::vector<uint8_t>& o_bytes) {
		const auto it = index.find(a_path);
		if (it == index.end())
			return false;
		std::ifstream file(std::filesystem::path(std::u8string(it->second.begin(), it->second.end())), std::ios::binary | std::ios::ate);
		if (!file)
			return false;
		o_bytes.resize(static_cast<size_t>(file.tellg()));
		file.seekg(0);
		return static_cast<bool>(file.read(reinterpret_cast<char*>(o_bytes.data()), static_cast<std::streamsize>(o_bytes.size())));
	};
	settings.resolve = [](const HairKey&) { return std::optional(MakePresetStyle(HairPreset::Auto)); };
	std::vector<PreparationJob> jobs;
	for (const auto& line : Lines(a_argv[4])) {
		const auto tab = line.find('\t');
		std::string name = line.substr(0, tab), model = line.substr(tab + 1);
		jobs.push_back({ model, name, model, {}, false });
		std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		settings.parts.emplace(name, model);
	}
	const size_t parts = jobs.size();
	for (const auto& line : Lines(a_argv[5]))
		jobs.push_back({ line, {}, {}, {}, true });

	int failures = 0;
	const auto check = [&](bool a_ok, const char* a_what) {
		if (!a_ok)
			std::printf("FAIL %s\n", a_what), ++failures;
	};
	const AssetCache cache(folder);
	{
		Preparation run(cache, folder);
		auto start = std::chrono::steady_clock::now();
		run.Start({ jobs.begin(), jobs.begin() + static_cast<ptrdiff_t>(parts) }, settings, threads);
		const auto parted = Wait(run);
		Print("hair parts", parted, Seconds(start));
		start = std::chrono::steady_clock::now();
		run.Start({ jobs.begin() + static_cast<ptrdiff_t>(parts), jobs.end() }, settings, threads);
		const auto headed = Wait(run);
		Print("NPC heads", headed, Seconds(start));
	}
	const auto usage = cache.Measure();
	PROCESS_MEMORY_COUNTERS memory{};
	GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory));
	std::printf("cache: %u entries, %.0f MB; peak memory %.0f MB\n", usage.entries, static_cast<double>(usage.bytes) / 1048576.0, static_cast<double>(memory.PeakWorkingSetSize) / 1048576.0);
	{
		Preparation run(cache, folder);
		auto start = std::chrono::steady_clock::now();
		run.Start(jobs, settings, threads);
		const auto again = Wait(run);
		Print("again", again, Seconds(start));
		check(again.converted == 0 && again.known > 0, "a second run converts nothing");

		run.Forget();
		cache.Trim(usage.bytes / 2);
		const auto trimmed = cache.Measure();
		check(trimmed.bytes <= usage.bytes / 2 && trimmed.entries > 0, "Trim keeps to its limit");
		start = std::chrono::steady_clock::now();
		run.Start(jobs, settings, threads);
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		run.SetThreads(0);
		run.Stop();
		const auto stopped = run.GetProgress();
		Print("stopped", stopped, Seconds(start));
		check(!stopped.running && stopped.done < stopped.total, "a run stops when told to");
	}
	std::printf("%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
