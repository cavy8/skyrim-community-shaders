#include "HairForms.h"

namespace Strands
{
	namespace
	{
		constexpr uint32_t kMaxFileBytes = 512u << 20;

		using HeadPart = RE::BGSHeadPart;

		std::string ToLower(std::string_view a_text)
		{
			std::string result{ a_text };
			std::ranges::transform(result, result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return result;
		}

		std::string MeshPath(const std::string& a_model)
		{
			return a_model.starts_with("meshes\\") ? a_model : "meshes\\" + a_model;
		}

		bool IsHair(const HeadPart* a_part)
		{
			return a_part && a_part->type == HeadPart::HeadPartType::kHair && a_part->GetModel() && *a_part->GetModel();
		}

		PreparationJob PartJob(const HeadPart& a_part)
		{
			PreparationJob job;
			job.model = ToLower(a_part.GetModel());
			job.path = MeshPath(job.model);
			job.headPart = a_part.formEditorID.c_str();
			if (a_part.textureSet)
				if (const char* diffuse = a_part.textureSet->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse))
					job.diffuse = diffuse;
			return job;
		}

		/** The hair an NPC has: its own head parts', else its race's. */
		std::vector<const HeadPart*> HairOf(const RE::TESNPC& a_npc)
		{
			std::vector<const HeadPart*> hair;
			for (int i = 0; a_npc.headParts && i < a_npc.numHeadParts; ++i)
				if (IsHair(a_npc.headParts[i]))
					hair.push_back(a_npc.headParts[i]);
			if (hair.empty() && a_npc.race) {
				const auto* face = a_npc.race->faceRelatedData[a_npc.GetSex() == RE::SEX::kFemale ? RE::SEXES::kFemale : RE::SEXES::kMale];
				if (face && face->headParts)
					std::ranges::copy_if(*face->headParts, std::back_inserter(hair), IsHair);
			}
			return hair;
		}
	}

	HairForms CollectHairForms(bool a_all)
	{
		HairForms result;
		auto* data = RE::TESDataHandler::GetSingleton();
		if (!data)
			return result;
		for (const auto* part : data->GetFormArray<HeadPart>())
			if (IsHair(part))
				result.parts.emplace(ToLower(part->formEditorID.c_str()), ToLower(part->GetModel()));

		std::unordered_map<const HeadPart*, uint32_t> worn;
		std::vector<std::pair<const RE::TESNPC*, std::vector<const HeadPart*>>> heads;
		for (const auto* npc : data->GetFormArray<RE::TESNPC>()) {
			if (!npc || !npc->race || !npc->race->data.flags.any(RE::RACE_DATA::Flag::kFaceGenHead))
				continue;
			auto hair = HairOf(*npc);
			if (hair.empty())
				continue;
			for (const auto* part : hair)
				worn[part] += npc->IsPlayer() ? 0x10000u : 1u;
			heads.emplace_back(npc, std::move(hair));
		}
		std::vector<std::pair<uint32_t, const HeadPart*>> parts;
		for (const auto& [part, count] : worn)
			parts.emplace_back(count, part);
		std::ranges::sort(parts, [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second->GetFormID() < b.second->GetFormID(); });
		for (const auto& [count, part] : parts)
			result.jobs.push_back(PartJob(*part));

		// Heads by how common their hair is, so heads with the same hair follow one another and share its texture.
		std::ranges::sort(heads, [&](const auto& a, const auto& b) {
			const auto *left = a.second.front(), *right = b.second.front();
			return left != right ? std::pair{ worn[left], left->GetFormID() } > std::pair{ worn[right], right->GetFormID() } : a.first->GetFormID() < b.first->GetFormID();
		});
		for (const auto& [npc, hair] : heads) {
			const auto* file = npc->GetFile(0);
			if (!file)
				continue;
			PreparationJob job;
			job.head = true;
			job.path = std::format("meshes\\actors\\character\\facegendata\\facegeom\\{}\\{:08x}.nif", ToLower(file->GetFilename()), npc->GetLocalFormID());
			result.jobs.push_back(std::move(job));
		}

		if (a_all) {
			for (const auto* part : data->GetFormArray<HeadPart>())
				if (IsHair(part) && !worn.contains(part))
					result.jobs.push_back(PartJob(*part));
			std::unordered_set<std::string> seen;
			for (const auto* addon : data->GetFormArray<RE::TESObjectARMA>()) {
				using Slot = RE::BGSBipedObjectForm::BipedObjectSlot;
				if (!addon || !addon->bipedModelData.bipedObjectSlots.any(Slot::kHair, Slot::kLongHair))
					continue;
				for (const auto& model : addon->bipedModels) {
					const char* path = model.GetModel();
					if (!path || !*path)
						continue;
					PreparationJob job;
					job.model = ToLower(path);
					job.path = MeshPath(job.model);
					if (seen.insert(job.path).second)
						result.jobs.push_back(std::move(job));
				}
			}
		}
		return result;
	}

	bool ReadGameFile(const std::string& a_path, std::vector<uint8_t>& o_bytes)
	{
		RE::BSResourceNiBinaryStream file(a_path);
		if (!file.good() || !file.stream || file.stream->totalSize > kMaxFileBytes)
			return false;
		o_bytes.resize(file.stream->totalSize);
		return !o_bytes.empty() && file.read(o_bytes.data(), static_cast<uint32_t>(o_bytes.size()));
	}
}
