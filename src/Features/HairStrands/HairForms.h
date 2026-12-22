#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "Preparation.h"

namespace Strands
{
	/** @brief The hair the game's data holds, as work for a Preparation. */
	struct HairForms
	{
		std::vector<PreparationJob> jobs;                    // hair parts, the most worn first, then NPC heads (then wigs)
		std::unordered_map<std::string, std::string> parts;  // Preparation::Settings::parts
	};

	/**
	 * @brief Lists the files hair comes from. Main thread, once the game's data is loaded.
	 * @param a_all Every hair part, and hair worn as equipment, rather than the parts characters have.
	 */
	HairForms CollectHairForms(bool a_all);

	/** @brief Reads a game file, loose or in an archive, its path relative to Data. */
	bool ReadGameFile(const std::string& a_path, std::vector<uint8_t>& o_bytes);
}
