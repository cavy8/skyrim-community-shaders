#include "StrandRenderer.h"

#include <algorithm>
#include <bit>
#include <sstream>

#include "AssetFile.h"
#include "CardMovers.h"
#include "Deferred.h"
#include "HairLocks.h"
#include "HairOrnaments.h"
#include "MeshExtract.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Wind.h"

namespace Strands
{
	namespace
	{
		constexpr uint32_t kMaxRunningJobs = 2;
		constexpr uint32_t kInstanceEvictFrames = 300;  // unseen this long: free its buffers
		constexpr uint32_t kAssetEvictFrames = 1800;    // unused this long: free the asset
		constexpr uint32_t kMinDrawnStrands = 64;
		constexpr uint32_t kFramesAlone = 10;  // drawn this long without the hair it goes with, a shape is looked at again
		constexpr float kLodHysteresis = 1.05f;
		constexpr float kTucked = 0.5f;  // units behind the cards, besides what their waves and curls stand out, from which strands grown under them come loose
		constexpr float kMostTucked = 1.5f;
		constexpr float kGrownFadeStart = 0.7f;              // of the strand distance: from here on cards give way less to the strands grown under them
		constexpr float kGrownLeastShare = 0.5f;             // of those strands within the budget: with fewer, too
		constexpr float kStrandPixels = 0.9f;                // the least width of a strand laid on a card
		constexpr float2 kStyledStrandPixels{ 0.7f, 1.4f };  // how wide they must be to be drawn where the hair has not moved: none and all of them
		constexpr float kDrawnStrands = 0.7f;                // the share of those that is drawn at a fullness of 1
		constexpr float kWidestStrand = 8.0f;                // how many times wider they get far off, as fewer are drawn
		constexpr float kCurledGiveWay = 0.45f;              // how far cards painted with coils thin out under them: strands bunch along the coils and leave gaps
		constexpr float kPaintedCurlCoherence = 0.95f;       // painted locks curl as one, their strands a little apart
		constexpr float kHiddenViewportOrigin = 30000.0f;    // past any render target, even scaled by dynamic resolution
		constexpr float kHiddenViewportSize = 1024.0f;       // big enough to read the dynamic resolution scale back from

		// Simulation.
		constexpr uint32_t kGridCells = 16 * 16 * 24 * 5;  // HairStrandsGrid::LayerCells, the locks' layers and the one of all hair
		constexpr uint32_t kGridStride = 7 * sizeof(int32_t);
		constexpr uint32_t kMaxSimGapFrames = 2;    // unsimulated longer than this: restart from the targets
		constexpr float kSimFadeStart = 0.75f;      // of the physics distance
		constexpr float kTeleportDistance = 40.0f;  // a root moving further in one frame restarts its strand,
		constexpr float kTeleportSpeed = 4000.0f;   // or, in a long frame, moving faster than this (units/s)
		constexpr float kWindSpeed = 260.0f;        // units/s (about 4 m/s) at the weather's full wind: hair lies in the lee of the head
		// Hair is loose while the head goes or turns: from the first of these speeds on, and all of it at the
		// second (units/s, of what lies kStirRadius units from the head's centre). A walk or a glance aside is
		// enough, breathing is not. It takes and loses it at these rates (1/s).
		constexpr float kStirRadius = 8.0f;
		constexpr float kStirFrom = 10.0f;
		constexpr float kStirFull = 35.0f;
		constexpr float kStirRate = 10.0f;
		constexpr float kStirSettleRate = 1.5f;
		constexpr float kStillAir = 0.12f;  // of the weather's full wind: most clear weather has this much, and hair hangs still in it
		// Body colliders, radii at scale 1: well inside a body, so hair resting on it stays put.
		constexpr float kNeckRadius = 3.0f;
		constexpr float kChestRadius = 5.5f;
		constexpr float kBackRadius = 6.5f;
		constexpr float kShoulderRadius = 3.5f;
		constexpr float kArmRadius = 3.0f;
		// Head field (the actor's head mesh as a radial height field, see BuildHeadField).
		constexpr uint32_t kHeadFieldSize = 64;           // HAIR_STRANDS_HEAD_FIELD_SIZE: texels a side, about 3 degrees each
		constexpr float kHeadFieldSampleSpacing = 0.2f;   // units between the surface points splatted into it
		constexpr float kHeadFieldMinHeadWeight = 0.5f;   // vertices less on the head bone (the neck) are left to the neck capsule
		constexpr float kHeadFieldMaxRadius = 30.0f;      // units; anything further out is not the head
		constexpr uint32_t kHeadFieldFillPasses = 3;      // closes eye and mouth holes; the neck opening stays empty
		constexpr float kHeadFieldMinCoverage = 0.5f;     // of the directions; less and the head sphere is used
		constexpr float kHeadFieldMaxRadiusRatio = 1.5f;  // of the median radius: the nose, not a muzzle or ear tips
		constexpr float kHeadFieldMinMedianRatio = 0.7f;  // median radius over the head sphere's: a head round the same centre
		constexpr float kHeadFieldMaxMedianRatio = 2.0f;
		// Body collision (BodySdf.h): how far off the body a point is kept, at scale 1. A point whose
		// target lies closer, or inside, is kept as its target lies; pressed hard, the others come as near as the least.
		constexpr float kBodyMinClearance = 0.14f;
		constexpr float kBodyMaxClearance = 0.35f;
		constexpr float kBodyCardClearance = 0.9f;  // the same for strands that carry cards: about half a lock's thickness
		// and theirs for kBodyMinClearance: between two vertices a card is flat and what is worn is round, and the surface that
		// is known of it lies a little under the one drawn.
		constexpr float kBodyCardMinClearance = 0.4f;
		// A head part's extra parts (its ponytail, side locks, beads, hairline).
		constexpr float kHangingExtra = 14.0f;       // units from the head bone: hair reaching past it hangs, and converts with the hair
		constexpr float kOrnamentHeadWeight = 0.5f;  // a shape beside a wig is worn on it if this much of its skin is the head's
		constexpr float kReachStretch = 1.2f;        // conservative field padding for displaced hair
		constexpr float kReachMargin = 2.0f;         // and these units more

		const wchar_t* kLightingShaderPath = L"Data\\Shaders\\HairStrands\\StrandLighting.hlsl";
		const wchar_t* kCardShaderPath = L"Data\\Shaders\\HairStrands\\CardLighting.hlsl";
		const wchar_t* kCardDepthShaderPath = L"Data\\Shaders\\HairStrands\\CardDepth.hlsl";
		const wchar_t* kSkinShaderPath = L"Data\\Shaders\\HairStrands\\StrandSkin.cs.hlsl";
		const wchar_t* kCardSkinShaderPath = L"Data\\Shaders\\HairStrands\\CardSkin.cs.hlsl";
		const wchar_t* kSimShaderPath = L"Data\\Shaders\\HairStrands\\StrandSim.cs.hlsl";
		const wchar_t* kGridShaderPath = L"Data\\Shaders\\HairStrands\\GuideGrid.cs.hlsl";
		const char* kGridShaderFailure = "Guide grid shader failed to compile; guides simulate independently";
		const wchar_t* kBodySdfShaderPath = L"Data\\Shaders\\HairStrands\\BodySdf.cs.hlsl";
		const char* kSkinShaderFailure = "Strand skinning shader failed to compile; strands are off";
		constexpr const char* kCardSkinShaderFailure = "Card skinning shader failed to compile; hair keeps its cards";
		const char* kSimShaderFailure = "Strand simulation shader failed to compile; strands are not simulated";
		const char* kBodySdfShaderFailure = "Body field shader failed to compile; hair collides with bone capsules";

		using LightingFlags = SIE::ShaderCache::LightingShaderFlags;
		using UtilityFlags = SIE::ShaderCache::UtilityShaderFlags;

		std::string ToLower(std::string_view a_text)
		{
			std::string result{ a_text };
			std::ranges::transform(result, result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return result;
		}

		// The Lighting shader's TexcoordOffset for a pass: its material's UV offset and scale.
		float4 MaterialTexcoordOffset(const RE::BSRenderPass* a_pass)
		{
			const auto* property = a_pass->shaderProperty;
			if (!property || property->GetRTTI() != globals::rtti::BSLightingShaderPropertyRTTI.get())
				return { 0.0f, 0.0f, 1.0f, 1.0f };
			const auto* material = static_cast<const RE::BSLightingShaderProperty*>(property)->material;
			if (!material)
				return { 0.0f, 0.0f, 1.0f, 1.0f };
			return { material->texCoordOffset[0].x, material->texCoordOffset[0].y, material->texCoordScale[0].x, material->texCoordScale[0].y };
		}

		// --- Hair classification ---

		struct HeadPartMatch
		{
			bool underFace = false;                   // the geometry hangs under the face node: a head part
			const RE::BGSHeadPart* part = nullptr;    // the head part it belongs to, if the NPC record lists it
			const RE::BGSHeadPart* parent = nullptr;  // the part it goes with as an extra part, if any
		};

		// The head part named a_partName among a_parts, or among their extra parts. A part can be both: the game
		// lists a hair's extra parts beside it when the hair is put on again. It goes with the hair all the same.
		bool MatchHeadPart(RE::BGSHeadPart** a_parts, uint32_t a_count, const RE::BSFixedString& a_partName, HeadPartMatch& o_match)
		{
			if (!a_parts)
				return false;
			for (uint32_t i = 0; i < a_count; ++i) {
				const auto* part = a_parts[i];
				if (!part)
					continue;
				if (part->formEditorID == a_partName) {
					o_match.part = part;
					if (part->type == RE::BGSHeadPart::HeadPartType::kHair)
						return true;
					continue;
				}
				for (const auto* extra : part->extraParts) {
					if (extra && extra->formEditorID == a_partName) {
						o_match.part = extra;
						o_match.parent = part;
						return true;
					}
				}
			}
			return o_match.part != nullptr;
		}

		// The model path (relative to Meshes) of the worn item whose nif a_geometry came from, or
		// null if it is not part of any: the biped records each worn piece's model and the node it
		// attached, which is an ancestor of the geometry.
		const char* FindWornModel(RE::Actor* a_actor, const RE::BSGeometry* a_geometry)
		{
			const auto& biped = a_actor->GetCurrentBiped();
			if (!biped)
				return nullptr;
			for (const auto& object : biped->objects) {
				const auto* attached = object.partClone.get();
				if (!attached || !object.part)
					continue;
				for (const RE::NiAVObject* node = a_geometry; node; node = node->parent) {
					if (node == attached) {
						const char* model = object.part->GetModel();
						return model && *model ? model : nullptr;
					}
				}
			}
			return nullptr;
		}

		bool HasAlpha(const RE::BSGeometry* a_geometry)
		{
			const auto& property = a_geometry->GetGeometryRuntimeData().alphaProperty;
			if (!property || property->GetRTTI() != globals::rtti::NiAlphaPropertyRTTI.get())
				return false;
			const auto* alpha = static_cast<const RE::NiAlphaProperty*>(property.get());
			return alpha->GetAlphaTesting() || alpha->GetAlphaBlending();
		}

		bool HasHairSlot(RE::NiSkinInstance* a_skin)
		{
			auto* dismember = netimmerse_cast<RE::BSDismemberSkinInstance*>(a_skin);
			if (!dismember)
				return false;
			const auto& data = dismember->GetRuntimeData();
			if (!data.partitions || data.numPartitions <= 0 || static_cast<uint32_t>(data.numPartitions) > a_skin->skinPartition->numPartitions)
				return false;
			for (int32_t i = 0; i < data.numPartitions; ++i) {
				const auto slot = data.partitions[i].slot;
				// Hair and long hair, including the corresponding dismember slots.
				if (slot == 31 || slot == 41 || slot == 131 || slot == 141)
					return true;
			}
			return false;
		}

		// The hair-tint material: what the HAIR technique, and so every hair shading feature,
		// treats as hair. Hair worn as equipment (wigs) has only this to go by.
		bool IsHairTintShader(const RE::BSShaderProperty* a_property)
		{
			if (!a_property || a_property->GetRTTI() != globals::rtti::BSLightingShaderPropertyRTTI.get())
				return false;
			const auto* lightingProperty = static_cast<const RE::BSLightingShaderProperty*>(a_property);
			return (lightingProperty->material && lightingProperty->material->GetFeature() == RE::BSShaderMaterial::Feature::kHairTint) ||
			       lightingProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kHairTint);
		}

		bool IsHairTintShader(const RE::BSRenderPass* a_pass)
		{
			return IsHairTintShader(a_pass->shaderProperty);
		}

		// What tells one hair texture from another: the diffuse path the material's texture set
		// names, else the diffuse texture object itself. Empty for a material with neither.
		std::string DiffuseKey(const RE::BSShaderProperty* a_property)
		{
			if (!a_property || a_property->GetRTTI() != globals::rtti::BSLightingShaderPropertyRTTI.get())
				return {};
			const auto* material = static_cast<const RE::BSLightingShaderMaterialBase*>(static_cast<const RE::BSLightingShaderProperty*>(a_property)->material);
			if (!material)
				return {};
			if (material->textureSet) {
				if (const char* path = material->textureSet->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse); path && *path)
					return ToLower(path);
			}
			return material->diffuseTexture ? std::format("{}", static_cast<const void*>(material->diffuseTexture.get())) : std::string{};
		}

		void VisitGeometry(RE::NiAVObject* a_object, int a_depth, const std::function<void(RE::BSGeometry*)>& a_visit)
		{
			if (!a_object)
				return;
			if (auto* node = a_object->AsNode()) {
				if (a_depth > 0) {
					for (auto& child : node->GetChildren())
						VisitGeometry(child.get(), a_depth - 1, a_visit);
				}
				return;
			}
			if (auto* geometry = a_object->AsGeometry())
				a_visit(geometry);
		}

		// The hair a_partRoot goes with though the NPC's record lists no such part, or null. Face meshes are
		// exported apart from the records and can hold parts these do not: the second layer of a hair whose
		// part has lost it, say. Left alone it would be drawn as the game poses it, unmoving, through
		// the hair. Such a part is the hair's if it is hair on the hair's own texture, or a copy of its mesh.
		const RE::BGSHeadPart* FindUnlistedHair(RE::TESNPC* a_npc, RE::NiNode* a_faceNode, RE::NiAVObject* a_partRoot)
		{
			struct Look
			{
				std::string texture;
				uint32_t vertices = 0;
			};
			const auto lookOf = [](RE::NiAVObject* a_root) {
				Look look;
				VisitGeometry(a_root, 4, [&](RE::BSGeometry* a_geometry) {
					const auto& data = a_geometry->GetGeometryRuntimeData();
					const auto* skin = data.skinInstance.get();
					if (look.texture.empty() && skin && skin->skinPartition && HasAlpha(a_geometry) && IsHairTintShader(data.shaderProperty.get()))
						look = { DiffuseKey(data.shaderProperty.get()), skin->skinPartition->vertexCount };
				});
				return look;
			};
			const Look own = lookOf(a_partRoot);
			if (own.texture.empty())
				return nullptr;
			const auto isAlike = [&](RE::NiAVObject* a_hair) {
				const Look hair = lookOf(a_hair);
				return !hair.texture.empty() && (hair.texture == own.texture || hair.vertices == own.vertices);
			};
			const auto findIn = [&](RE::BGSHeadPart** a_parts, uint32_t a_count) -> const RE::BGSHeadPart* {
				for (uint32_t i = 0; a_parts && i < a_count; ++i) {
					if (!a_parts[i] || a_parts[i]->type != RE::BGSHeadPart::HeadPartType::kHair)
						continue;
					for (auto& child : a_faceNode->GetChildren())
						if (child && child.get() != a_partRoot && child->name == a_parts[i]->formEditorID && isAlike(child.get()))
							return a_parts[i];
				}
				return nullptr;
			};
			if (a_npc->HasOverlays())
				if (const auto* hair = findIn(a_npc->GetBaseOverlays(), a_npc->GetNumBaseOverlays()))
					return hair;
			return findIn(a_npc->headParts, static_cast<uint32_t>(std::max<std::int8_t>(a_npc->numHeadParts, 0)));
		}

		// Head parts hang under the actor's skinned face node, each as a child named by the
		// part's editor ID; the geometry's ancestor right under that node names its part.
		HeadPartMatch FindHeadPart(RE::Actor* a_actor, RE::NiAVObject* a_object)
		{
			HeadPartMatch match;
			auto* faceNode = a_actor->GetFaceNodeSkinned();
			if (!faceNode)
				return match;
			RE::NiAVObject* partRoot = a_object;
			while (partRoot && partRoot->parent != faceNode)
				partRoot = partRoot->parent;
			if (!partRoot)
				return match;
			match.underFace = true;
			auto* npc = a_actor->GetActorBase();
			if (!npc)
				return match;
			if (npc->HasOverlays() && MatchHeadPart(npc->GetBaseOverlays(), npc->GetNumBaseOverlays(), partRoot->name, match))
				return match;
			if (!MatchHeadPart(npc->headParts, static_cast<uint32_t>(std::max<std::int8_t>(npc->numHeadParts, 0)), partRoot->name, match))
				match.parent = FindUnlistedHair(npc, faceNode, partRoot);
			return match;
		}

		uint32_t TriangleCount(const RE::NiSkinPartition* a_partition)
		{
			uint32_t triangles = 0;
			for (uint32_t p = 0; p < a_partition->numPartitions; ++p)
				triangles += a_partition->partitions[p].triangles;
			return triangles;
		}

		// Splits ShaderCache::GetDefinesString ("NAME=VALUE NAME ...") into macro pairs.
		std::shared_ptr<std::vector<std::pair<std::string, std::string>>> ParseDefines(const std::string& a_defines)
		{
			auto result = std::make_shared<std::vector<std::pair<std::string, std::string>>>();
			std::istringstream stream(a_defines);
			std::string token;
			while (stream >> token) {
				const auto equals = token.find('=');
				if (equals == std::string::npos)
					result->emplace_back(token, "");
				else
					result->emplace_back(token.substr(0, equals), token.substr(equals + 1));
			}
			return result;
		}

		float Smoothstep(float a_edge0, float a_edge1, float a_x)
		{
			const float t = std::clamp((a_x - a_edge0) / std::max(a_edge1 - a_edge0, 1e-4f), 0.0f, 1.0f);
			return t * t * (3.0f - 2.0f * t);
		}

		float3 ToFloat3(const RE::NiPoint3& a_point)
		{
			return { a_point.x, a_point.y, a_point.z };
		}

		// Geometry labels are negative evidence only: these are no hair, whatever their material.
		bool IsNamedNotHair(const RE::BSGeometry* a_geometry)
		{
			return IsProxyName(a_geometry->name.c_str()) || IsOrnamentName(a_geometry->name.c_str());
		}

		// Called on discovery, never per draw. Equal counts are common for
		// mirrored strips and repeated ornaments. Require matching bind geometry,
		// texture coordinates, skin and topology before suppressing another draw.
		uint64_t ShapeSignature(RE::BSGeometry* a_geometry, std::unordered_map<RE::BSGeometry*, uint64_t>& a_cache)
		{
			auto [slot, fresh] = a_cache.try_emplace(a_geometry, 0);
			if (!fresh)
				return slot->second;
			HairMeshData mesh;
			std::string error;
			if (!ExtractHairMesh(a_geometry, mesh, error))
				return 0;
			uint64_t hash = 0xCBF29CE484222325ull;
			const auto append = [&](const auto& values) {
				for (const auto b : std::as_bytes(std::span(values)))
					hash = (hash ^ static_cast<uint8_t>(b)) * 0x100000001B3ull;
			};
			append(mesh.positions);
			append(mesh.uvs);
			append(mesh.indices);
			append(mesh.boneIndices);
			append(mesh.boneWeights);
			append(mesh.boneBindPositions);
			for (const auto& name : mesh.boneNames)
				append(name);
			slot->second = hash;
			return hash;
		}

		/** A hair shape that shares its texture with others of its hair. */
		struct GroupMember
		{
			RE::BSGeometry* geometry = nullptr;  // live only while the scene graph is: the render thread, this frame
			std::string name;
			uint32_t vertexCount = 0;
			uint32_t triangleCount = 0;
			uint64_t signature = 0;
			bool extra = false;  // of an extra part of the hair's head part
		};

		// True if a_child of the face node is a part the NPC's record does not list that goes with a_hair.
		bool IsUnlistedPartOf(RE::Actor* a_actor, RE::NiAVObject* a_child, const RE::BGSHeadPart& a_hair)
		{
			const auto match = FindHeadPart(a_actor, a_child);
			return match.underFace && !match.part && match.parent == &a_hair;
		}

		// What a_geometry's hair hangs under: for a head part, its hair's node and then the nodes of
		// that part's extra parts (a_geometry may be any of them); for hair worn as equipment, the
		// parent node.
		std::vector<RE::NiAVObject*> FindHairRoots(RE::Actor* a_actor, RE::BSGeometry* a_geometry)
		{
			auto* faceNode = a_actor->GetFaceNodeSkinned();
			RE::NiAVObject* root = a_geometry;
			while (root && root->parent && root->parent != faceNode)
				root = root->parent;
			if (!root || !root->parent)
				return { a_geometry->parent };
			const auto match = FindHeadPart(a_actor, a_geometry);
			const auto* hair = match.parent ? match.parent : match.part;
			if (!hair || hair->type != RE::BGSHeadPart::HeadPartType::kHair)
				return { root };
			std::vector<RE::NiAVObject*> roots;
			for (auto& child : faceNode->GetChildren()) {
				if (!child)
					continue;
				if (child->name == hair->formEditorID)
					roots.insert(roots.begin(), child.get());
				else if (std::ranges::any_of(hair->extraParts, [&](const RE::BGSHeadPart* a_part) { return a_part && a_part->formEditorID == child->name; }) ||
						 IsUnlistedPartOf(a_actor, child.get(), *hair))
					roots.push_back(child.get());
			}
			// Without the hair itself, its extra parts have nothing to go with.
			if (roots.empty() || roots.front()->name != hair->formEditorID)
				return { root };
			return roots;
		}

		bool SameAlpha(const RE::BSGeometry* a_a, const RE::BSGeometry* a_b)
		{
			const auto* a = static_cast<const RE::NiAlphaProperty*>(a_a->GetGeometryRuntimeData().alphaProperty.get());
			const auto* b = static_cast<const RE::NiAlphaProperty*>(a_b->GetGeometryRuntimeData().alphaProperty.get());
			return a->GetAlphaTesting() == b->GetAlphaTesting() && a->GetAlphaBlending() == b->GetAlphaBlending();
		}

		// The skin's head bone, or -1.
		int32_t FindHeadBone(const HairMeshData& a_mesh)
		{
			for (size_t b = 0; b < a_mesh.boneNames.size(); ++b)
				if (_strnicmp(a_mesh.boneNames[b].c_str(), "NPC Head", 8) == 0)
					return static_cast<int32_t>(b);
			return -1;
		}

		// True for hair hanging off the head (or wholly on other bones); not for a hairline or a cap.
		bool HangsOffHead(RE::BSGeometry* a_geometry)
		{
			HairMeshData mesh;
			std::string error;
			if (!ExtractHairMesh(a_geometry, mesh, error))
				return false;
			const int32_t head = FindHeadBone(mesh);
			if (head < 0 || static_cast<size_t>(head) >= mesh.boneBindPositions.size())
				return true;
			const float3 centre = mesh.boneBindPositions[head];
			return std::ranges::any_of(mesh.positions, [&](const float3& a_p) { return (a_p - centre).LengthSquared() > kHangingExtra * kHangingExtra; });
		}

		// The shapes of a_geometry's hair that share its texture, converted together as one hair
		// (as the hair designer converts them): skinned hair cards with alpha under the same head
		// part (or, for hair worn as equipment, the same parent node), in scene order; then those of the
		// head part's extra parts that hang and are drawn alike (a ponytail, a braid's lower half). A second
		// copy of a shape (matching mesh signature: hair shipped as alpha-tested and
		// blended layers of one mesh) is a layer, not another shape: a_geometry stands in for
		// the copy it matches. A shape skinned to a bone the first shape is not skinned to is
		// left to convert on its own. Fewer than two shapes: the hair converts on its own.
		std::vector<GroupMember> FindShapeGroup(RE::Actor* a_actor, RE::BSGeometry* a_geometry, uint64_t a_signature,
			std::unordered_map<RE::BSGeometry*, uint64_t>& a_cache)
		{
			const auto roots = FindHairRoots(a_actor, a_geometry);
			const std::string texture = DiffuseKey(a_geometry->GetGeometryRuntimeData().shaderProperty.get());
			if (texture.empty())
				return {};

			std::vector<GroupMember> members;
			bool extra = false;
			const auto visit = [&](RE::BSGeometry* geometry) {
				const auto& data = geometry->GetGeometryRuntimeData();
				auto* skin = data.skinInstance.get();
				if (!skin || !skin->skinPartition || !skin->skinData || !skin->bones || !HasAlpha(geometry) || !IsHairTintShader(data.shaderProperty.get()) ||
					DiffuseKey(data.shaderProperty.get()) != texture || IsNamedNotHair(geometry))
					return;
				GroupMember member{ geometry, geometry->name.c_str(), skin->skinPartition->vertexCount, TriangleCount(skin->skinPartition.get()) };
				member.signature = geometry == a_geometry ? a_signature : ShapeSignature(geometry, a_cache);
				if (!member.signature)
					return;
				if (member.signature == a_signature) {
					member.geometry = a_geometry;
					member.name = a_geometry->name.c_str();
				}
				if (std::ranges::any_of(members, [&](const GroupMember& m) { return m.signature == member.signature; }))
					return;
				member.extra = extra;
				if (extra && (!SameAlpha(geometry, members.front().geometry) || !HangsOffHead(geometry)))
					return;
				members.push_back(std::move(member));
			};
			for (auto* root : roots) {
				VisitGeometry(root, 4, visit);
				if (members.empty())
					return {};
				extra = true;
			}
			if (members.size() < 2)
				return {};

			// Every shape after the first must be skinned to the first's bones (the same nodes), one of an
			// extra part to one of them (AppendShape finds the rest a stand-in).
			const auto* hostSkin = members.front().geometry->GetGeometryRuntimeData().skinInstance.get();
			const uint32_t hostBones = hostSkin->skinData->GetBoneCount();
			std::erase_if(members, [&](const GroupMember& a_member) {
				const auto* skin = a_member.geometry->GetGeometryRuntimeData().skinInstance.get();
				if (skin == hostSkin)
					return false;
				const uint32_t bones = skin->skinData->GetBoneCount();
				const auto shared = std::count_if(skin->bones, skin->bones + bones, [&](const auto* a_bone) { return std::find(hostSkin->bones, hostSkin->bones + hostBones, a_bone) != hostSkin->bones + hostBones; });
				return a_member.extra ? shared == 0 : static_cast<uint32_t>(shared) < bones;
			});
			if (members.size() < 2 || std::ranges::none_of(members, [&](const GroupMember& m) { return m.geometry == a_geometry; }))
				return {};
			return members;
		}

		// The other shapes worn with a_geometry's hair (a_members, on their own texture): beads, ribbons,
		// a second layer of hair. For equipment, only those skinned mostly to the head: a wig can come in one
		// file with clothes. WearOrnament decides which of them go with the hair.
		std::vector<GroupMember> FindOrnaments(RE::Actor* a_actor, RE::BSGeometry* a_geometry, uint64_t a_signature, const std::vector<GroupMember>& a_members,
			std::unordered_map<RE::BSGeometry*, uint64_t>& a_cache)
		{
			const std::string texture = DiffuseKey(a_geometry->GetGeometryRuntimeData().shaderProperty.get());
			const auto* faceNode = a_actor->GetFaceNodeSkinned();
			std::vector<GroupMember> ornaments;
			for (auto* root : FindHairRoots(a_actor, a_geometry)) {
				const bool worn = !faceNode || root->parent != faceNode;
				VisitGeometry(root, 4, [&](RE::BSGeometry* geometry) {
					const auto& data = geometry->GetGeometryRuntimeData();
					auto* skin = data.skinInstance.get();
					if (geometry == a_geometry || !skin || !skin->skinPartition || !skin->skinData || !skin->bones || IsProxyName(geometry->name.c_str()) ||
						!data.shaderProperty || data.shaderProperty->GetRTTI() != globals::rtti::BSLightingShaderPropertyRTTI.get())
						return;
					const uint64_t signature = ShapeSignature(geometry, a_cache);
					if (!signature)
						return;
					// A copy of the hair itself is a layer of it, drawn in step (FindStrandTwin).
					if (DiffuseKey(data.shaderProperty.get()) == texture &&
						(signature == a_signature || std::ranges::any_of(a_members, [&](const GroupMember& m) { return m.signature == signature; })))
						return;
					if (worn) {
						HairMeshData mesh;
						std::string error;
						if (!ExtractHairMesh(geometry, mesh, error))
							return;
						const int32_t head = FindHeadBone(mesh);
						float onHead = 0.0f, total = 0.0f;
						for (size_t v = 0; v < mesh.boneIndices.size(); ++v)
							for (int i = 0; i < 4; ++i) {
								total += mesh.boneWeights[v][i];
								if (mesh.boneIndices[v][i] == head)
									onHead += mesh.boneWeights[v][i];
							}
						if (head < 0 || onHead < kOrnamentHeadWeight * total)
							return;
					}
					ornaments.push_back({ geometry, geometry->name.c_str(), skin->skinPartition->vertexCount, TriangleCount(skin->skinPartition.get()), signature });
				});
			}
			return ornaments;
		}

		// The cards strands collide with: those they do not carry.
		std::unique_ptr<CardCollisionMesh> BuildKeptCollision(const StrandAssetData& a_data, const std::vector<CardsToStrands::ChainCurve>& a_chains)
		{
			if (!a_data.carried)
				return BuildCardCollisionMesh(a_data.cardVertices, a_data.cardIndices, a_chains);
			std::vector<CardVertex> vertices;
			std::vector<uint32_t> indices;
			std::unordered_map<uint32_t, uint32_t> moved;
			for (size_t t = 0; t + 2 < a_data.HairIndexCount(); t += 3) {
				const uint32_t* v = &a_data.cardIndices[t];
				if (a_data.cardVertices[v[0]].Carried() || a_data.cardVertices[v[1]].Carried() || a_data.cardVertices[v[2]].Carried())
					continue;
				for (int k = 0; k < 3; ++k) {
					const auto [it, inserted] = moved.try_emplace(v[k], static_cast<uint32_t>(vertices.size()));
					if (inserted)
						vertices.push_back(a_data.cardVertices[v[k]]);
					indices.push_back(it->second);
				}
			}
			return BuildCardCollisionMesh(vertices, indices, a_chains);
		}

		// Appends a_member, a shape skinned to the same skeleton, to io_mesh: in io_mesh's skin space
		// (through the bind pose of the bone they share that a_member leans on most) and on io_mesh's bones.
		// A bone io_mesh is not skinned to (a braid's lower half on the pelvis) gives way to the nearest it is.
		bool AppendShape(HairMeshData& io_mesh, const RE::NiSkinInstance* a_skin, const HairMeshData& a_member, const RE::NiSkinInstance* a_memberSkin, std::string& o_error)
		{
			const uint32_t hostBones = a_skin->skinData->GetBoneCount();
			const uint32_t memberBones = a_memberSkin->skinData->GetBoneCount();
			std::vector<int32_t> boneMap(memberBones, -1);
			for (uint32_t b = 0; b < memberBones; ++b) {
				const auto* it = std::find(a_skin->bones, a_skin->bones + hostBones, a_memberSkin->bones[b]);
				if (it != a_skin->bones + hostBones)
					boneMap[b] = static_cast<int32_t>(it - a_skin->bones);
			}
			std::vector<float> use(memberBones, 0.0f);
			for (size_t v = 0; v < a_member.boneIndices.size(); ++v) {
				for (int i = 0; i < 4; ++i) {
					const uint16_t bone = a_member.boneIndices[v][i];
					const float weight = a_member.boneWeights[v][i];
					if (weight > 0.0f && bone < memberBones)
						use[bone] += weight;
				}
			}
			uint32_t lean = memberBones;
			for (uint32_t b = 0; b < memberBones; ++b)
				if (boneMap[b] >= 0 && (lean == memberBones || use[b] > use[lean]))
					lean = b;
			if (lean == memberBones || std::ranges::none_of(use, [](float a_use) { return a_use > 0.0f; })) {
				o_error = "it shares no bone with the first shape";
				return false;
			}

			// Member skin space -> that bone -> the first shape's skin space.
			const RE::NiTransform toHost = a_skin->skinData->GetBoneDataSkinToBone(static_cast<uint32_t>(boneMap[lean])).Invert() * a_memberSkin->skinData->GetBoneDataSkinToBone(lean);
			const auto point = [&](const float3& a_p) { return ToFloat3(toHost * RE::NiPoint3(a_p.x, a_p.y, a_p.z)); };
			for (uint32_t b = 0; b < memberBones; ++b) {
				if (boneMap[b] >= 0)
					continue;
				const RE::NiPoint3 at = toHost * a_memberSkin->skinData->GetBoneDataSkinToBone(b).Invert().translate;
				float nearest = FLT_MAX;
				for (uint32_t h = 0; h < hostBones; ++h)
					if (const float d = a_skin->skinData->GetBoneDataSkinToBone(h).Invert().translate.GetSquaredDistance(at); d < nearest) {
						nearest = d;
						boneMap[b] = static_cast<int32_t>(h);
					}
			}
			const auto direction = [&](const float3& a_d) {
				float3 d = ToFloat3(toHost.rotate * RE::NiPoint3(a_d.x, a_d.y, a_d.z));
				d.Normalize();
				return d;
			};

			const auto base = static_cast<uint32_t>(io_mesh.positions.size());
			const size_t count = a_member.positions.size();
			// An attribute one shape lacks is dropped from all: the conversion takes it per vertex or not at all.
			const auto merge = [&](std::vector<float3>& io_values, const std::vector<float3>& a_values) {
				if (io_values.size() != base || a_values.size() != count) {
					io_values.clear();
					return;
				}
				for (const auto& value : a_values)
					io_values.push_back(direction(value));
			};
			merge(io_mesh.normals, a_member.normals);
			merge(io_mesh.tangents, a_member.tangents);
			merge(io_mesh.bitangents, a_member.bitangents);
			if (!io_mesh.colours.empty() || !a_member.colours.empty()) {
				io_mesh.colours.resize(base, { 255, 255, 255, 255 });
				io_mesh.colours.insert(io_mesh.colours.end(), a_member.colours.begin(), a_member.colours.end());
				io_mesh.colours.resize(base + count, { 255, 255, 255, 255 });
			}
			for (const auto& p : a_member.positions)
				io_mesh.positions.push_back(point(p));
			io_mesh.uvs.insert(io_mesh.uvs.end(), a_member.uvs.begin(), a_member.uvs.end());
			for (size_t v = 0; v < count; ++v) {
				std::array<uint16_t, 4> bones{};
				for (int i = 0; i < 4; ++i) {
					const uint16_t bone = a_member.boneIndices[v][i];
					bones[i] = bone < memberBones && boneMap[bone] >= 0 ? static_cast<uint16_t>(boneMap[bone]) : 0;
				}
				io_mesh.boneIndices.push_back(bones);
				io_mesh.boneWeights.push_back(a_member.boneWeights[v]);
			}
			for (uint32_t index : a_member.indices)
				io_mesh.indices.push_back(base + index);
			return true;
		}

		/** Puts back, when it goes, every compute binding the strands' dispatches touch. */
		class ComputeBindings
		{
		public:
			static constexpr UINT kSRVs = 11;

			ComputeBindings()
			{
				auto* context = globals::d3d::context;
				context->CSGetShader(shader.put(), nullptr, nullptr);
				context->CSGetConstantBuffers(0, kCBs, buffers);
				context->CSGetShaderResources(0, kSRVs, srvs);
				context->CSGetUnorderedAccessViews(0, kUAVs, uavs);
				context->CSGetSamplers(0, 1, &sampler);
			}

			~ComputeBindings()
			{
				auto* context = globals::d3d::context;
				context->CSSetUnorderedAccessViews(0, kUAVs, uavs, nullptr);
				context->CSSetShaderResources(0, kSRVs, srvs);
				context->CSSetSamplers(0, 1, &sampler);
				context->CSSetConstantBuffers(0, kCBs, buffers);
				context->CSSetShader(shader.get(), nullptr, 0);
				const auto release = [](auto* a_binding) {
					if (a_binding)
						a_binding->Release();
				};
				std::ranges::for_each(uavs, release);
				std::ranges::for_each(srvs, release);
				std::ranges::for_each(buffers, release);
				release(sampler);
			}

			ComputeBindings(const ComputeBindings&) = delete;
			ComputeBindings& operator=(const ComputeBindings&) = delete;

		private:
			static constexpr UINT kUAVs = 5, kCBs = 2;
			winrt::com_ptr<ID3D11ComputeShader> shader;
			ID3D11Buffer* buffers[kCBs]{};
			ID3D11ShaderResourceView* srvs[kSRVs]{};
			ID3D11UnorderedAccessView* uavs[kUAVs]{};
			ID3D11SamplerState* sampler = nullptr;
		};

		// The rendered frame, counted at Present: the same for a hair's depth prepass and its
		// lighting pass, whichever order the feature's per-frame hooks run in.
		uint32_t RenderFrame()
		{
			return globals::state->frameCount;
		}

		// The strands' colour texture, mips included; null if it cannot be created.
		winrt::com_ptr<ID3D11ShaderResourceView> CreateColourTexture(const StrandColourImage& a_image, uint64_t& o_bytes)
		{
			o_bytes = 0;
			if (!a_image.width || !a_image.height || a_image.mips.empty())
				return nullptr;
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = a_image.width;
			desc.Height = a_image.height;
			desc.MipLevels = static_cast<UINT>(a_image.mips.size());
			desc.ArraySize = 1;
			desc.Format = a_image.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			std::vector<D3D11_SUBRESOURCE_DATA> init(a_image.mips.size());
			uint32_t width = a_image.width;
			uint32_t height = a_image.height;
			for (size_t k = 0; k < init.size(); ++k) {
				if (width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
					a_image.mips[k].size() != static_cast<size_t>(width) * height) {
					logger::warn("[HairStrands] invalid strand colour mip {} for {}x{} texture", k, a_image.width, a_image.height);
					o_bytes = 0;
					return nullptr;
				}
				init[k] = { a_image.mips[k].data(), width * sizeof(uint32_t), 0 };
				o_bytes += a_image.mips[k].size() * sizeof(uint32_t);
				width = std::max(width >> 1, 1u);
				height = std::max(height >> 1, 1u);
			}
			winrt::com_ptr<ID3D11Texture2D> texture;
			winrt::com_ptr<ID3D11ShaderResourceView> srv;
			// TextureDownscaler treats initialized mip chains as file textures. Upload after creation
			// so this generated texture keeps the dimensions used by the strand shader.
			if (FAILED(globals::d3d::device->CreateTexture2D(&desc, nullptr, texture.put()))) {
				o_bytes = 0;
				return nullptr;
			}
			Util::SetResourceName(texture.get(), "HairStrands::StrandColour");
			for (size_t k = 0; k < init.size(); ++k)
				globals::d3d::context->UpdateSubresource(texture.get(), static_cast<UINT>(k), nullptr, init[k].pSysMem, init[k].SysMemPitch, 0);
			if (FAILED(globals::d3d::device->CreateShaderResourceView(texture.get(), nullptr, srv.put()))) {
				o_bytes = 0;
				return nullptr;
			}
			Util::SetResourceName(srv.get(), "HairStrands::StrandColour SRV");
			return srv;
		}

		// Octahedral map of a unit direction to [0, 1]^2, as HairStrandsSkin::HeadFieldUV.
		float2 OctahedralUV(float3 a_direction)
		{
			a_direction /= std::max(std::abs(a_direction.x) + std::abs(a_direction.y) + std::abs(a_direction.z), 1e-8f);
			float2 p{ a_direction.x, a_direction.y };
			if (a_direction.z < 0.0f)
				p = { (1.0f - std::abs(a_direction.y)) * (a_direction.x >= 0.0f ? 1.0f : -1.0f), (1.0f - std::abs(a_direction.x)) * (a_direction.y >= 0.0f ? 1.0f : -1.0f) };
			return { p.x * 0.5f + 0.5f, p.y * 0.5f + 0.5f };
		}

		int32_t FindBone(const std::vector<std::string>& a_names, std::string_view a_fragment)
		{
			for (size_t b = 0; b < a_names.size(); ++b) {
				if (ToLower(a_names[b]).find(a_fragment) != std::string::npos)
					return static_cast<int32_t>(b);
			}
			return -1;
		}

		/**
		 * Whether a bone is one the game animates that hair is made to follow. The rest are a physics mod's: hair's
		 * own chains, and the body's soft parts, whose weights long hair is sometimes given.
		 */
		bool IsSkeletonBone(const char* a_name)
		{
			static constexpr const char* kBones[] = { "NPC Head", "NPC Neck", "NPC Spine", "NPC L Clavicle", "NPC R Clavicle", "NPC L UpperArm", "NPC R UpperArm",
				"NPC L Forearm", "NPC R Forearm", "NPC Pelvis", "NPC COM", "NPC Root", "NPC L Thigh", "NPC R Thigh" };
			return a_name && std::ranges::any_of(kBones, [&](const char* a_bone) { return _strnicmp(a_name, a_bone, std::strlen(a_bone)) == 0; });
		}

		// Whether a bone is a physics mod's for hair to swing on, rather than for the body's soft parts.
		bool IsHairPhysicsBone(const char* a_name)
		{
			if (!a_name || !*a_name || IsSkeletonBone(a_name))
				return false;
			static constexpr const char* kBody[] = { "npc ", "cme ", "breast", "belly", "butt" };
			const std::string name = ToLower(a_name);
			return std::ranges::none_of(kBody, [&](const char* a_part) { return name.find(a_part) != std::string::npos; });
		}

		// The actor's head mesh: the geometry of its Face head part, a child of the face node
		// named by the part's editor ID (or the first skinned geometry under that child).
		RE::BSGeometry* FindFaceGeometry(RE::Actor* a_actor)
		{
			auto* faceNode = a_actor->GetFaceNodeSkinned();
			auto* npc = a_actor->GetActorBase();
			if (!faceNode || !npc)
				return nullptr;
			const auto find = [&](RE::BGSHeadPart** a_parts, uint32_t a_count) -> RE::BSGeometry* {
				for (uint32_t i = 0; a_parts && i < a_count; ++i) {
					const auto* part = a_parts[i];
					if (!part || part->type != RE::BGSHeadPart::HeadPartType::kFace)
						continue;
					auto* object = faceNode->GetObjectByName(part->formEditorID);
					if (auto* geometry = object ? object->AsGeometry() : nullptr)
						return geometry;
					if (auto* node = object ? object->AsNode() : nullptr) {
						for (auto& child : node->GetChildren()) {
							auto* geometry = child ? child->AsGeometry() : nullptr;
							if (geometry && geometry->GetGeometryRuntimeData().skinInstance)
								return geometry;
						}
					}
				}
				return nullptr;
			};
			if (npc->HasOverlays()) {
				if (auto* geometry = find(npc->GetBaseOverlays(), npc->GetNumBaseOverlays()))
					return geometry;
			}
			return find(npc->headParts, static_cast<uint32_t>(std::max<std::int8_t>(npc->numHeadParts, 0)));
		}

		// True if a_target is a_node or hangs under it within a_depth levels. a_target is only
		// compared, never read.
		bool Contains(RE::NiAVObject* a_node, const RE::NiAVObject* a_target, int a_depth)
		{
			if (!a_node)
				return false;
			if (a_node == a_target)
				return true;
			auto* node = a_depth > 0 ? a_node->AsNode() : nullptr;
			if (!node)
				return false;
			for (auto& child : node->GetChildren()) {
				if (Contains(child.get(), a_target, a_depth - 1))
					return true;
			}
			return false;
		}

		// The skin instance of a layer's twin (or an ornament's hair), drawn from the layer's pass. The twin's
		// geometry is read only once it is found under the same actor's face node, or beside the layer in
		// worn equipment, which proves it alive.
		RE::NiSkinInstance* LiveTwinSkin(RE::BSGeometry* a_layerGeometry, RE::BSGeometry* a_twinGeometry, const RE::NiSkinInstance* a_twinSkin, uint32_t a_twinVertexCount)
		{
			auto* userData = a_layerGeometry->GetUserData();
			auto* actor = userData ? userData->As<RE::Actor>() : nullptr;
			auto* faceNode = actor ? actor->GetFaceNodeSkinned() : nullptr;
			bool alive = faceNode && Contains(faceNode, a_twinGeometry, 3);
			RE::NiAVObject* beside = a_layerGeometry->parent;
			for (int up = 0; up < 4 && beside && !alive; ++up, beside = beside->parent)
				alive = Contains(beside, a_twinGeometry, 4);
			if (!alive)
				return nullptr;
			auto* skin = a_twinGeometry->GetGeometryRuntimeData().skinInstance.get();
			if (!skin || skin != a_twinSkin || !skin->skinPartition || !skin->skinData || skin->skinPartition->vertexCount != a_twinVertexCount)
				return nullptr;
			return skin;
		}
	}

	struct StrandRenderer::Asset
	{
		enum class State
		{
			Readback,  // waiting for the texture's alpha (and the flow map) to reach the CPU
			Queued,
			Running,
			Ready,
			Failed
		};

		std::string key;
		bool players = false;         // the player's hair: converted before any other's
		uint32_t serial = 0;          // tells a replaced asset from its successor
		std::vector<ShapeId> shapes;  // the shapes it stands for, the drawing one first
		State state = State::Queued;
		std::string error;
		HairMeshData mesh;                         // released once the job starts
		std::vector<HairMeshData> ornamentMeshes;  // the shapes worn on it, by HairOrnament::id; released with it
		std::vector<HairOrnament> ornaments;       // those that go with it
		CoverageReadback readback;                 // decoded into mesh.coverage and colourImage by the job
		CoverageReadback flowReadback;             // decoded into mesh.flow by the job
		StrandColourImage colourImage;             // taken when the job finishes
		CardMesh cards;                            // the same
		StrandStyle style;
		bool useCache = false;
		bool keep = false;  // add the conversion to the cache; not for a style still being edited
		AssetCache::Hit hit = AssetCache::Hit::None;
		std::future<std::unique_ptr<StrandAssetData>> job;

		uint32_t strandCount = 0;
		uint32_t pointsPerStrand = 0;
		float averageLength = 0.0f;
		SeedMode seedingUsed = SeedMode::Roots;
		CardsToStrands::PaintedCurl paintedCurl;
		uint32_t guideCount = 0;
		int32_t headBone = -1;
		float3 headCentre;
		float headRadius = 0.0f;
		float reach = 0.0f;  // skin units from headCentre to the furthest strand point
		uint32_t guidePointCount = 0;
		std::unique_ptr<Buffer> guideRest;  // what is simulated: guidePointCount points of each guide
		std::unique_ptr<Buffer> restPoints;
		std::unique_ptr<Buffer> strandInfo;
		winrt::com_ptr<ID3D11ShaderResourceView> colour;  // the strands' colour texture; null: the card texture
		uint64_t colourBytes = 0;
		uint32_t lastUsedFrame = 0;

		// The cards the hair keeps (braids, ties, the hair gathered into them), and the chains the
		// hanging braids among them swing on: palette bones from chainBoneBase on.
		std::unique_ptr<Buffer> cardVertices;  // DrawnCardVertex
		std::unique_ptr<Buffer> cardMovers;    // CardMover: what they go with (CardMesh)
		winrt::com_ptr<ID3D11Buffer> cardIndices;
		uint32_t cardVertexCount = 0;
		uint32_t cardIndexCount = 0;  // the hair's own; ornaments follow
		uint32_t indexCount = 0;      // with all that follows them
		uint32_t moverCount = 0;
		uint32_t ornamentFirstMover = 0;
		LockSet locks;  // the hair's cards cut into locks (CutLocks)
		uint32_t lockFirstMover = 0;
		std::unique_ptr<Buffer> strandNodes;    // DrawnStrandPoint: the strands laid on them,
		std::vector<uint32_t> strandIndexEnds;  // where in the indices each ends,
		uint32_t strandFirstIndex = 0;          // and the first begins
		uint32_t strandNodeCount = 0;
		float cardStrandWidth = kCardStrandWidth;  // StrandAssetData::cardStrandWidth
		float cardsGiveWay = 1.0f;                 // CardDrawCB::gather
		std::vector<CardsToStrands::ChainCurve> chains;
		uint32_t chainBoneBase = 0;
		uint32_t chainBoneCount = 0;
		bool carried = false;                              // its cards are the whole hair, moved by the strands, which are not drawn...
		uint32_t grown = 0;                                // ...but those of its first guides, so many, are, beneath the cards (GrowStrands)
		bool still = false;                                // nothing in it moves: the game's own cards serve
		std::unique_ptr<CardCollisionMesh> cardCollision;  // the kept cards, for the strands to collide with

		uint64_t GpuBytes() const
		{
			return static_cast<uint64_t>(strandCount) * (pointsPerStrand * sizeof(RestPoint) + sizeof(StrandInfo)) + static_cast<uint64_t>(guideCount) * guidePointCount * sizeof(RestPoint) + colourBytes +
			       static_cast<uint64_t>(cardVertexCount) * sizeof(DrawnCardVertex) + static_cast<uint64_t>(strandNodeCount) * sizeof(DrawnStrandPoint) + static_cast<uint64_t>(moverCount) * sizeof(CardMover) + static_cast<uint64_t>(indexCount) * sizeof(uint32_t) +
			       (cardCollision ? cardCollision->GpuBytes() : 0);
		}
	};

	struct StrandRenderer::Instance
	{
		// Validation of the cached geometry pointer (never dereferenced outside the draw hooks).
		RE::NiSkinInstance* skinInstance = nullptr;
		uint32_t vertexCount = 0;

		HairKey key;
		RE::FormID actorId = 0;
		uint64_t signature = 0;
		std::string diffuse;
		bool isHair = false;  // drawn as strands when converted
		bool layer = false;   // a card layer over hair drawn as strands: hidden while its twin has strands
		bool hosted = false;  // a shape of a hair converted with the first shape on its texture: hidden while that one has strands
		uint64_t hostSignature = 0;
		uint32_t framesAlone = 0;  // not hair: frames drawn since it was looked at, or last seen with the hair it goes with
		uint32_t looks = 0;        // times it was looked at again
		std::vector<uint64_t> group;
		bool blended = false;  // alpha-blended cards: drawn forward, after the deferred passes, with no depth prepass
		bool isPlayer = false;
		bool physicsHair = false;  // has bones for a physics mod to move it by
		ActorGroup owner = ActorGroup::Other;
		bool converted = false;
		bool authored = false;
		bool edited = false;
		std::string source;
		StrandStyle style;   // as drawn...
		StrandStyle chosen;  // ...and as its style file or the editor has it, whoever wears it
		uint32_t styleGeneration = UINT32_MAX;
		uint32_t grownDescriptor = 0;  // the lighting permutation the strands grown under its cards are drawn in
		bool grownReady = false;       // their shaders are there
		bool fading = false;           // the actor fades out: only cards can
		float cardsGiveWay = 0.0f;     // how far the cards may give way to those strands
		uint32_t paintedCurlFrom = 0;  // the serial of the asset whose painted curl the automatic style took

		std::shared_ptr<Asset> asset;      // drawn
		std::shared_ptr<Asset> nextAsset;  // generating for a changed style

		std::unique_ptr<Buffer> skinned;
		uint32_t skinnedCapacity = 0;
		std::unique_ptr<Buffer> movedCards;
		uint32_t movedCardCapacity = 0;
		bool cardHistory = false;             // movedCards holds last frame's cards...
		uint32_t cardHistoryPart = 0;         // ...of this part of it (Skin)
		std::unique_ptr<Buffer> guideState;   // simulated guide points, kept between frames
		std::unique_ptr<Buffer> guideJoints;  // what they do to the cards
		uint32_t guideCapacity = 0;
		std::unique_ptr<Buffer> guideGrid;  // where they find each other
		std::unique_ptr<Buffer> palette;
		uint32_t paletteBones = 0;
		std::vector<float4> paletteData;
		std::vector<float4> previousAbsolute;  // last frame's palette, absolute translations
		uint32_t previousFrame = 0;            // RenderFrame() of previousAbsolute
		float stirred = 0.0f;                  // SkinCB::stirred

		uint32_t lastSeenFrame = 0;
		uint32_t lastSkinnedFrame = UINT32_MAX;  // RenderFrame() of the last skinning
		float distance = 0.0f;
		bool allowed = false;
		float budgetScale = 1.0f;
		bool lodActive = false;
		uint32_t strandDescriptor = 0;           // lighting permutation whose strand shaders drew this hair last
		uint32_t lastPrepassFrame = UINT32_MAX;  // RenderFrame() in which the depth prepass drew the strands
		uint32_t layerDrawFrame = UINT32_MAX;    // RenderFrame() in which its alpha-tested layer drew the strands
		uint32_t cardDepthDescriptor = 0;        // lighting permutation whose card shaders drew the kept cards' prepass depth
		uint32_t cardDepthFrame = UINT32_MAX;    // RenderFrame() in which they did
		uint32_t ornamentFrame = UINT32_MAX;     // RenderFrame() in which it was last drawn as an ornament of a hair

		// Drawn as strands (its locks) or as cards (SettleLook).
		uint32_t lookFrame = UINT32_MAX;  // RenderFrame() in which it was decided
		float pixelsPerUnit = 0.0f;       // how large it was last drawn
		bool wantsLocks = false;          // chosen, near enough...
		bool locks = false;               // ...and its shaders are compiled
		uint32_t cardStrands = 0;         // how many of the strands on its cards are drawn
		float cardStrandWidth = 1.0f;     // and how many times as wide as they are
		float leastStrandWidth = 0.0f;    // units, per unit of distance

		// This frame's draw parameters.
		bool drawThisFrame = false;
		uint32_t activeStrands = 0;
		uint32_t subdivisions = 1;
		float widthScale = 1.0f;
		float minWidthPerDistance = 0.0f;
		float previousWidthScale = 1.0f;
		float previousMinWidthPerDistance = 0.0f;
		uint32_t historyPoints = 0;
		uint32_t historySerial = 0;
		float3 skinEye;
		float3 skinPreviousEye;

		// Simulation.
		float simWeight = 0.0f;              // 1 up close, fading to 0 (plain skinning) at the physics distance
		float3 simEye;                       // camera the stored guide state is relative to
		uint32_t lastSimFrame = UINT32_MAX;  // RenderFrame() of the last simulation; UINT32_MAX: restart
		uint32_t firstGuide = 0;             // the first guide it simulated
		bool metBody = false;                // the guides have collided with the actor's body field
		uint32_t simAssetSerial = 0;         // the asset the stored guide state belongs to
		CardField cardField;                 // round the cards it keeps
		/** The simulation of the frame it was last drawn in, run with every other hair's in RunSimulations. */
		struct Queued
		{
			std::shared_ptr<Asset> asset;
			SkinCB constants;
			CardFieldRequest cards;  // without a mesh: none to keep off
			bool wantsBody = false;  // the actor has a collision mesh
			float3 eye;
			uint32_t frame = 0;  // RenderFrame()
		};
		std::optional<Queued> queued;
		std::unique_ptr<Buffer> headField;      // the actor's head surface; null: the head sphere
		uint32_t headFieldSerial = UINT32_MAX;  // the asset the head field was built (or tried) for

		// Chains of hanging braids, on the CPU: state relative to chainEye, restarted with the asset.
		std::vector<CardsToStrands::ChainSimulator> chainSims;
		float3 chainEye;
		uint32_t chainSerial = 0;
		uint32_t lastChainFrame = UINT32_MAX;

		// Capsules the hair keeps out of, world space: (end A, radius), (end B, unused).
		std::array<float4, kMaxColliders * 2> colliders{};
		std::array<float4, kMaxColliders * 2> previousColliders{};  // last frame's; this frame's without them
		uint32_t colliderCount = 0;
		uint32_t colliderFrame = UINT32_MAX;              // RenderFrame() they are of
		float4 texcoordOffset{ 0.0f, 0.0f, 1.0f, 1.0f };  // the material's UV offset and scale, for the kept cards
	};

	struct StrandRenderer::ShaderVariant
	{
		std::atomic<bool> vsDone{ false };
		std::atomic<bool> psDone{ false };
		winrt::com_ptr<ID3D11VertexShader> vs;
		winrt::com_ptr<ID3D11PixelShader> ps;

		bool Ready() const { return vsDone && psDone && vs && ps; }
		bool Failed() const { return vsDone && psDone && (!vs || !ps); }
	};

	StrandRenderer::StrandRenderer(StyleLibrary& a_library, const AssetCache& a_cache) :
		library(a_library),
		cache(a_cache),
		bodyCollision(std::make_unique<BodyCollision>())
	{}

	StrandRenderer::~StrandRenderer()
	{
		for (auto& [key, asset] : assets) {
			if (asset->job.valid())
				asset->job.wait();
		}
	}

	void StrandRenderer::Reset()
	{
		shapeSignatures.clear();
		instances.clear();
		ornamentHosts.clear();
		for (auto& [key, asset] : assets) {
			if (asset->job.valid())
				asset->job.wait();
		}
		assets.clear();
		jobQueue.clear();
		bodyCollision->Reset();
		fieldBuilder.Reset();
		gridAllocationFailed = false;
		currentPass = nullptr;
		currentInstance = nullptr;
		currentOrnament = nullptr;
		currentCardsOnly.reset();
		currentShape = nullptr;
		stats = {};
	}

	void StrandRenderer::ClearShaders()
	{
		{
			std::scoped_lock lock(variantMutex);
			// A compile still running holds its variant through the callback's shared state;
			// dropping the map entry only stops new draws from using it.
			variants.clear();
			cardVariants = {};
			cardDepth = {};
		}
		std::scoped_lock lock(computeShaderMutex);
		for (auto* slot : { &skinShader, &cardSkinShader, &simShader, &gridShader, &bodySkinShader, &bodySplatShader, &bodyFinalizeShader, &sheetFinalizeShader }) {
			slot->shader = nullptr;
			slot->requested = false;
			slot->failed = false;
			++slot->generation;
		}
	}

	void StrandRenderer::InvalidateStyles()
	{
		for (auto& [geometry, instance] : instances)
			instance->styleGeneration = UINT32_MAX;
	}

	void StrandRenderer::SetStyleOverride(const HairKey& a_key, std::optional<StrandStyle> a_style)
	{
		if (a_style)
			overrides[a_key.ToString()] = *a_style;
		else
			overrides.erase(a_key.ToString());
		InvalidateStyles();
	}

	std::optional<StrandStyle> StrandRenderer::GetStyleOverride(const HairKey& a_key) const
	{
		auto it = overrides.find(a_key.ToString());
		return it != overrides.end() ? std::optional<StrandStyle>{ it->second } : std::nullopt;
	}

	std::vector<InstanceView> StrandRenderer::GetInstances() const
	{
		std::vector<InstanceView> result;
		for (const auto& [geometry, instance] : instances) {
			if (!instance->isHair || frame - instance->lastSeenFrame > 2)
				continue;
			InstanceView view;
			view.key = instance->key;
			view.style = instance->chosen;
			view.converted = instance->converted;
			view.authored = instance->authored;
			view.edited = instance->edited;
			view.isPlayer = instance->isPlayer;
			view.source = instance->authored ? instance->source : std::string{};
			view.disabledByStyle = instance->isHair && !instance->style.enabled;
			view.distance = instance->distance;
			view.activeStrands = instance->drawThisFrame ? instance->activeStrands : 0;
			view.subdivisions = instance->subdivisions;
			view.drawn = DrawsStrands(*instance);
			view.carried = instance->asset && instance->asset->carried;
			view.locks = view.carried && instance->locks;
			view.grown = view.locks && instance->asset->grown > 0;
			const auto& shown = instance->nextAsset ? instance->nextAsset : instance->asset;
			using Status = InstanceView::Status;
			if (!instance->converted)
				view.status = Status::Cards;
			else if (!shown)
				view.status = Status::Waiting;
			else if (shown->state == Asset::State::Failed) {
				view.status = Status::Failed;
				view.error = shown->error;
			} else if (shown->state != Asset::State::Ready)
				view.status = Status::Generating;
			else
				view.status = Status::Ready;
			if (instance->asset && instance->asset->state == Asset::State::Ready) {
				view.strands = instance->asset->strandCount;
				view.pointsPerStrand = instance->asset->pointsPerStrand;
			}
			// One row per distinct hair: prefer the player's, then the nearest.
			auto same = std::ranges::find_if(result, [&](const InstanceView& v) { return v.key == view.key; });
			if (same == result.end())
				result.push_back(std::move(view));
			else if (view.isPlayer || (!same->isPlayer && view.distance < same->distance))
				*same = std::move(view);
		}
		std::ranges::sort(result, [](const InstanceView& a, const InstanceView& b) {
			return a.isPlayer != b.isPlayer ? a.isPlayer : a.distance < b.distance;
		});
		return result;
	}

	void StrandRenderer::BeginFrame(const RenderSettings& a_settings)
	{
		shapeSignatures.clear();
		settings = a_settings;
		++frame;
		currentPass = nullptr;
		currentInstance = nullptr;
		currentOrnament = nullptr;
		currentCardsOnly.reset();
		currentShape = nullptr;
		currentVariant = nullptr;
		currentDepthOnly = false;

		RunSimulations();

		// Simulation clock, once per frame: fixed steps shared by all hair, so every hair's steps end
		// at the same times. Paused, no step runs and the hair holds still.
		const bool paused = globals::game::ui && globals::game::ui->GameIsPaused();
		simFrame = simClock.Advance(paused ? 0.0f : RE::GetSecondsSinceLastFrame());

		wind = float3();
		if (settings.physics && !Util::IsInterior()) {
			Wind::Update();
			const auto& ambient = Wind::Get();
			const float speed = std::max(ambient.speed - kStillAir, 0.0f) / (1.0f - kStillAir) * kWindSpeed * settings.windStrength;
			wind = { ambient.direction.x * speed, ambient.direction.y * speed, 0.0f };
		}

		if (library.GetGeneration() != libraryGeneration) {
			libraryGeneration = library.GetGeneration();
			InvalidateStyles();
		}

		// Textures that reached the CPU: their hair can be generated now.
		for (auto& [key, asset] : assets) {
			if (asset->state != Asset::State::Readback)
				continue;
			// A readback is in flight while it has a staging texture.
			const auto poll = [&](CoverageReadback& a_readback, std::string_view a_failure) {
				if (!a_readback.staging)
					return false;
				const auto status = PollCoverageReadback(a_readback);
				if (status == ReadbackStatus::Failed)
					logger::warn("[HairStrands] {}: {}", asset->key, a_failure);
				return status == ReadbackStatus::Pending;
			};
			const bool texturePending = poll(asset->readback, "could not read the hair texture back; strands fill the whole cards");
			const bool flowPending = poll(asset->flowReadback, "could not read the flow map back; flow follows the texture");
			if (texturePending || flowPending)
				continue;
			asset->state = Asset::State::Queued;
			jobQueue.insert(asset->players ? jobQueue.begin() : jobQueue.end(), asset);
		}

		// Start queued generation jobs, a few at a time, and upload finished ones.
		uint32_t running = 0;
		for (auto& [key, asset] : assets) {
			if (asset->state != Asset::State::Running)
				continue;
			if (asset->job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
				++running;
				continue;
			}
			auto data = asset->job.get();
			const CardMesh cards = std::move(asset->cards);
			asset->cards = {};
			const StrandColourImage colourImage = std::move(asset->colourImage);
			asset->colourImage = {};
			if (!data) {
				asset->state = Asset::State::Failed;
				continue;
			}
			asset->strandCount = data->StrandCount();
			asset->pointsPerStrand = data->pointsPerStrand;
			asset->averageLength = data->averageLength;
			asset->seedingUsed = data->seedingUsed;
			asset->paintedCurl = data->paintedCurl;
			asset->guideCount = data->guideCount;
			asset->guidePointCount = data->guidePointCount;
			asset->headBone = data->headBone;
			asset->headCentre = data->headCentre;
			asset->headRadius = data->headRadius;
			asset->reach = 0.0f;
			for (const auto& point : data->points)
				asset->reach = std::max(asset->reach, (point.position - data->headCentre).Length());
			asset->carried = data->carried;
			asset->grown = data->grown;
			if (asset->carried)
				for (const auto& vertex : data->cardVertices)
					if (vertex.Carried())
						asset->reach = std::max(asset->reach, (vertex.position - data->headCentre).Length());
			asset->still = asset->carried && data->chains.empty() && std::ranges::none_of(data->cardVertices, [](const CardVertex& a_v) { return a_v.Carried(); });
			asset->cardVertexCount = static_cast<uint32_t>(data->cardVertices.size());
			asset->cardIndexCount = data->HairIndexCount();
			asset->indexCount = static_cast<uint32_t>(data->cardIndices.size());
			asset->locks = data->locks;
			asset->moverCount = static_cast<uint32_t>(cards.movers.size());
			asset->ornamentFirstMover = cards.ornamentFirstMover;
			asset->lockFirstMover = cards.lockFirstMover;
			asset->ornaments = data->ornaments;
			asset->chains = std::move(data->chains);
			asset->chainBoneBase = data->chainBoneBase;
			asset->chainBoneCount = data->chainBoneCount;
			try {
				// A hair kept wholly as cards (a braid on its own) has no strands.
				if (asset->strandCount > 0) {
					D3D11_SUBRESOURCE_DATA pointsInit{ data->points.data(), 0, 0 };
					D3D11_SUBRESOURCE_DATA strandsInit{ data->strands.data(), 0, 0 };
					asset->restPoints = std::make_unique<Buffer>(StructuredDesc(sizeof(RestPoint), static_cast<uint32_t>(data->points.size()), D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0), &pointsInit, "HairStrands::RestPoints");
					asset->restPoints->CreateSRV(BufferSRVDesc(static_cast<uint32_t>(data->points.size())));
					asset->strandInfo = std::make_unique<Buffer>(StructuredDesc(sizeof(StrandInfo), asset->strandCount, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0), &strandsInit, "HairStrands::StrandInfo");
					asset->strandInfo->CreateSRV(BufferSRVDesc(asset->strandCount));
					if (!data->guidePoints.empty()) {
						D3D11_SUBRESOURCE_DATA guidesInit{ data->guidePoints.data(), 0, 0 };
						const auto count = static_cast<uint32_t>(data->guidePoints.size());
						asset->guideRest = std::make_unique<Buffer>(StructuredDesc(sizeof(RestPoint), count, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0), &guidesInit, "HairStrands::GuideRestPoints");
						asset->guideRest->CreateSRV(BufferSRVDesc(count));
					}
				}
				if (asset->cardIndexCount > 0 && asset->cardVertexCount > 0) {
					D3D11_SUBRESOURCE_DATA verticesInit{ cards.vertices.data(), 0, 0 }, moversInit{ cards.movers.data(), 0, 0 };
					asset->cardMovers = std::make_unique<Buffer>(StructuredDesc(sizeof(CardMover), asset->moverCount, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0), &moversInit, "HairStrands::CardMovers");
					asset->cardMovers->CreateSRV(BufferSRVDesc(asset->moverCount));
					asset->cardVertices = std::make_unique<Buffer>(StructuredDesc(sizeof(DrawnCardVertex), asset->cardVertexCount, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0), &verticesInit, "HairStrands::CardVertices");
					asset->cardVertices->CreateSRV(BufferSRVDesc(asset->cardVertexCount));
					// Each strand is a strip two vertices wide: a point's are twice its number and the one after.
					auto indices = data->cardIndices;
					asset->strandFirstIndex = static_cast<uint32_t>(indices.size());
					asset->strandIndexEnds.reserve(data->cardStrandEnds.size());
					for (uint32_t point = 0; const uint32_t end : data->cardStrandEnds) {
						for (; point + 1 < end; ++point)
							for (const uint32_t corner : { 0u, 2u, 1u, 2u, 3u, 1u })
								indices.push_back(2 * point + corner);
						++point;
						asset->strandIndexEnds.push_back(static_cast<uint32_t>(indices.size()));
					}
					asset->indexCount = static_cast<uint32_t>(indices.size());
					if (!cards.strandPoints.empty()) {
						D3D11_SUBRESOURCE_DATA nodesInit{ cards.strandPoints.data(), 0, 0 };
						const auto count = static_cast<uint32_t>(cards.strandPoints.size());
						asset->strandNodes = std::make_unique<Buffer>(StructuredDesc(sizeof(DrawnStrandPoint), count, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0), &nodesInit, "HairStrands::StrandNodes");
						asset->strandNodes->CreateSRV(BufferSRVDesc(count));
						asset->strandNodeCount = count;
						asset->cardStrandWidth = data->cardStrandWidth;
						asset->cardsGiveWay = data->paintedCurl && data->paintedCurl.coiled ? kCurledGiveWay : 1.0f;
					}
					D3D11_BUFFER_DESC indexDesc{};
					indexDesc.ByteWidth = static_cast<uint32_t>(indices.size() * sizeof(uint32_t));
					indexDesc.Usage = D3D11_USAGE_IMMUTABLE;
					indexDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
					D3D11_SUBRESOURCE_DATA indicesInit{ indices.data(), 0, 0 };
					if (FAILED(globals::d3d::device->CreateBuffer(&indexDesc, &indicesInit, asset->cardIndices.put())))
						throw std::runtime_error("cannot create the card index buffer");
					Util::SetResourceName(asset->cardIndices.get(), "HairStrands::CardIndices");
					asset->cardCollision = BuildKeptCollision(*data, asset->chains);
					if (!asset->ornaments.empty())
						logger::info("[HairStrands] {}: {} of the shapes worn on it go with it", asset->key, asset->ornaments.size());
				} else {
					asset->cardIndexCount = 0;
					asset->cardVertexCount = 0;
					asset->moverCount = 0;
					asset->indexCount = 0;
					asset->locks = {};
					asset->ornaments.clear();
				}
				if (!colourImage.Empty() && asset->strandCount > 0 && (!asset->carried || asset->grown))
					asset->colour = CreateColourTexture(colourImage, asset->colourBytes);
				asset->state = Asset::State::Ready;
				const auto& conversion = data->conversion;
				if (!data->sourceFile.empty()) {
					if (asset->strandCount == 0 && asset->cardIndexCount == 0)
						logger::info("[HairStrands] {}: in {}, drawn by its part's first shape", asset->key, data->sourceFile);
					else
						logger::info("[HairStrands] {}: loaded from {}: {} strands x {} points (avg length {:.1f}, {} seeding), {} guides, head collider radius {:.1f}, {}; {} triangles kept as cards, {} chains ({} joints)", asset->key, data->sourceFile,
							asset->strandCount, asset->pointsPerStrand, asset->averageLength, asset->seedingUsed == SeedMode::Area ? "area" : "scalp", asset->guideCount, asset->headRadius,
							asset->colour ? std::format("{}x{} strand colour", colourImage.width, colourImage.height) : std::string("card colour"), asset->cardIndexCount / 3, asset->chains.size(), asset->chainBoneCount);
				} else {
					logger::info("[HairStrands] {}: {}{} strands x {} points (avg length {:.1f}, {} seeding), {} guides, head collider radius {:.1f}, {}{}; card guides: {} traced, {} repeats dropped, {} on the scalp, {} carrying on from rooted hair, {} following rooted hair, {} bridged to the scalp, {} too far from it, {} gathered into braids or ties, {} growing from them", asset->key, asset->hit == AssetCache::Hit::Exact ? "from the cache: " : asset->hit == AssetCache::Hit::Fitted ? "from the cache, fitted to this head: " :
																																																																																																																										 "",
						asset->strandCount,
						asset->pointsPerStrand, asset->averageLength, asset->seedingUsed == SeedMode::Area ? "area" : "scalp", asset->guideCount, asset->headRadius,
						asset->grown ? std::string("under the hair's cards") : asset->carried ? std::string(asset->still ? "nothing in it hangs: its cards stay as they are" : "carrying the hair's cards") :
																		   asset->colour      ? std::format("{}x{} strand colour", colourImage.width, colourImage.height) :
																								std::string("card colour"),
						data->flowMapShare > 0.0f ? std::format(", flow map on {:.0f}% of the hair", data->flowMapShare * 100.0f) : std::string(),
						conversion.cardGuides, conversion.redundantGuides, conversion.rootedGuides, conversion.continuedGuides, conversion.mergedGuides, conversion.bridgedGuides, conversion.droppedGuides,
						conversion.gatheredGuides, conversion.tiedGuides);
					if (const auto& curl = asset->paintedCurl)
						logger::info("[HairStrands] {}: painted with {} {:.2f} units long swinging {:.2f} to either side", asset->key, curl.coiled ? "curls" : "waves", curl.length, curl.amplitude);
					if (asset->cardIndexCount > 0)
						logger::info("[HairStrands] {}: {} of {} triangles kept as cards ({} braids, ties or buns), {} of them on {} chains ({} joints)", asset->key, conversion.cardTriangles + conversion.chainTriangles,
							conversion.totalTriangles, conversion.wovenPieces, conversion.chainTriangles, asset->chains.size(), asset->chainBoneCount);
				}
			} catch (const std::exception& e) {
				asset->state = Asset::State::Failed;
				asset->error = "GPU upload failed";
				logger::error("[HairStrands] {}: {}", asset->key, e.what());
			}
		}
		std::erase_if(jobQueue, [](const auto& a) { return a->state != Asset::State::Queued; });
		while (running < kMaxRunningJobs && !jobQueue.empty()) {
			auto asset = jobQueue.front();
			jobQueue.erase(jobQueue.begin());
			asset->state = Asset::State::Running;
			// Raw pointer: the task is stored in the future the asset owns. A running asset is
			// never evicted, and Reset() waits for every job before freeing assets.
			asset->job = std::async(std::launch::async, [asset = asset.get(), &cache = cache]() -> std::unique_ptr<StrandAssetData> {
				auto data = std::make_unique<StrandAssetData>();
				std::string error;
				bool ok = false;
				try {
					if (!asset->readback.bytes.empty()) {
						std::string coverageError;
						if (!DecodeCoverage(asset->readback, asset->mesh.coverage, &asset->colourImage, coverageError))
							logger::warn("[HairStrands] {}: {}; strands fill the whole cards", asset->key, coverageError);
						asset->readback = {};
					}
					bool loaded = false;
					if (!asset->style.asset.empty()) {
						const auto path = Util::PathHelpers::GetDataPath() / asset->style.asset;
						std::string loadError;
						switch (LoadAssetFile(path, asset->shapes, asset->mesh.boneNames, *data, loadError)) {
						case AssetLoad::Loaded:
							loaded = ok = true;
							break;
						case AssetLoad::NotCovered:
							loaded = true;
							error = std::format("{} has no part for {}; it keeps its cards", asset->style.asset, asset->shapes.front().name);
							break;
						case AssetLoad::Rejected:
							logger::warn("[HairStrands] {}: {}; converting it instead", asset->key, loadError);
							break;
						}
					}
					const bool woven = std::ranges::any_of(asset->shapes, [](const auto& a_shape) { return IsWovenName(a_shape.name); });
					const auto convert = [&](const StrandStyle& a_style, StrandAssetData& o_data, std::string& o_error) {
						const auto cacheKey = asset->useCache ? AssetCache::MakeKey(asset->mesh, a_style.GenerationHash()) : CacheKey{};
						const auto hit = asset->useCache ? cache.Load(asset->mesh, cacheKey, o_data) : AssetCache::Hit::None;
						if (hit == AssetCache::Hit::None) {
							if (!GenerateStrands(asset->mesh, a_style, o_data, o_error))
								return false;
							if (asset->useCache && asset->keep && !cache.Store(asset->mesh, cacheKey, o_data))
								logger::warn("[HairStrands] {}: the conversion could not be added to the cache", asset->key);
						}
						asset->hit = hit;
						return true;
					};
					if (!loaded) {
						if (!asset->flowReadback.bytes.empty()) {
							std::string flowError;
							if (!DecodeFlow(asset->flowReadback, asset->mesh.flow, flowError))
								logger::warn("[HairStrands] {}: flow map: {}; flow follows the texture", asset->key, flowError);
						}
						const bool generated = asset->style.look == HairLook::Auto && !woven && ChooseLook(asset->style) == HairLook::Generated;
						ok = generated && convert(GeneratedStyle(asset->style), *data, error);
						if (!ok) {
							if (generated)
								logger::info("[HairStrands] {}: strands cannot be generated for it: {}", asset->key, error);
							*data = {};
							ok = convert(asset->style, *data, error);
						}
					}
					asset->flowReadback = {};
					if (ok && data->carried)
						for (uint32_t id = 0; id < asset->ornamentMeshes.size(); ++id)
							WearOrnament(asset->ornamentMeshes[id], id, *data);
					if (ok && data->carried && asset->style.look != HairLook::Cards) {
						// Strands grown from the scalp, for the cards to give way to where the hair moves.
						StrandAssetData strands;
						std::string why;
						const bool hangs = std::ranges::any_of(data->cardVertices, [](const CardVertex& a_v) { return a_v.Carried() && a_v.Loose(); });
						bool grows = hangs && !woven && asset->style.asset.empty() && convert(GeneratedStyle(asset->style), strands, why) && strands.guideCount > 0;
						CutLocks(*data, asset->mesh.coverage, !grows);
						if (grows && !GrowStrands(*data, std::move(strands), asset->mesh.coverage))
							logger::warn("[HairStrands] {}: the strands generated for it do not go with its cards", asset->key);
						else if (hangs && !grows)
							logger::info("[HairStrands] {}: no strands grow under its cards{}{}", asset->key, why.empty() ? "" : ": ", why);
					}
				} catch (const std::exception& e) {
					error = e.what();  // bad_alloc on an absurd mesh must not reach the render thread
				}
				asset->mesh = {};
				asset->ornamentMeshes = {};
				if (!ok) {
					asset->error = error;
					logger::warn("[HairStrands] {}: not converted: {}", asset->key, error);
					return nullptr;
				}
				data->BindGuides();
				asset->cards = BuildCardMesh(*data);
				return data;
			});
			++running;
		}

		// Forget hair not drawn for a while (actors unloaded), and assets nobody uses.
		std::erase_if(instances, [&](const auto& item) { return frame - item.second->lastSeenFrame > kInstanceEvictFrames; });
		std::erase_if(ornamentHosts, [&](const auto& item) { return !instances.contains(item.second.hair); });
		for (const auto& [geometry, instance] : instances) {
			for (const auto* asset : { instance->asset.get(), instance->nextAsset.get() }) {
				if (asset)
					const_cast<Asset*>(asset)->lastUsedFrame = frame;
			}
		}
		std::erase_if(assets, [&](const auto& item) {
			const auto& asset = item.second;
			return asset->state != Asset::State::Running && asset->state != Asset::State::Queued && frame - asset->lastUsedFrame > kAssetEvictFrames;
		});

		// Budget: the player first, then the nearest converted hair seen last frame. An actor whose hair is
		// several shapes counts once.
		std::vector<Instance*> candidates;
		for (auto& [geometry, instance] : instances) {
			instance->allowed = false;
			if (instance->converted && instance->asset && instance->asset->state == Asset::State::Ready && frame - instance->lastSeenFrame <= 2)
				candidates.push_back(instance.get());
		}
		std::ranges::sort(candidates, [](const Instance* a, const Instance* b) {
			return a->isPlayer != b->isPlayer ? a->isPlayer : a->distance < b->distance;
		});
		uint64_t budget = settings.maxStrandsPerFrame;
		std::set<RE::FormID> actors;
		for (auto* instance : candidates) {
			const auto& asset = *instance->asset;
			if (budget < kMinDrawnStrands && !asset.carried)
				continue;
			if (!actors.contains(instance->actorId) && actors.size() >= settings.maxActors)
				continue;
			actors.insert(instance->actorId);
			const uint64_t wanted = asset.carried && !asset.grown ? 0 : instance->lodActive ? std::max<uint32_t>(instance->activeStrands, kMinDrawnStrands) :
			                                                                                  asset.strandCount;
			instance->allowed = true;
			instance->budgetScale = wanted > budget ? static_cast<float>(budget) / wanted : 1.0f;
			budget -= std::min<uint64_t>(budget, wanted);
		}

		// Statistics for the previous frame.
		bodyCollision->BeginFrame();
		const auto body = bodyCollision->GetStats();
		stats = {};
		stats.bodyActors = body.actors;
		stats.bodyTriangles = body.triangles;
		stats.bodyFields = body.fieldsBuilt;
		stats.cardFields = std::exchange(cardFieldsBuilt, 0u);
		stats.gpuBytes = body.gpuBytes + fieldBuilder.GpuBytes();
		for (const auto& [geometry, instance] : instances) {
			if (!instance->isHair || frame - instance->lastSeenFrame > 2)
				continue;
			++stats.trackedHair;
			stats.convertedHair += instance->converted ? 1 : 0;
			stats.gpuBytes += static_cast<uint64_t>(instance->skinnedCapacity) * sizeof(SkinnedPoint) + static_cast<uint64_t>(instance->movedCardCapacity) * sizeof(MovedCard) + static_cast<uint64_t>(instance->guideCapacity) * (sizeof(GuidePoint) + sizeof(GuideJoint)) +
			                  (instance->guideGrid ? kGridCells * kGridStride : 0u) + instance->cardField.GpuBytes();
		}
		for (const auto& [key, asset] : assets) {
			++stats.assets;
			stats.pendingJobs += (asset->state == Asset::State::Readback || asset->state == Asset::State::Queued || asset->state == Asset::State::Running) ? 1 : 0;
			stats.gpuBytes += asset->state == Asset::State::Ready ? asset->GpuBytes() : 0;
		}
		stats.strandsDrawn = strandsThisFrame;
		stats.drawnHair = drawnThisFrame;
		stats.simulatedHair = simulatedThisFrame;
		stats.guidesSimulated = guidesThisFrame;
		stats.cardTrianglesDrawn = cardTrianglesThisFrame;
		stats.chainsSimulated = chainsThisFrame;
		strandsThisFrame = 0;
		drawnThisFrame = 0;
		simulatedThisFrame = 0;
		guidesThisFrame = 0;
		cardTrianglesThisFrame = 0;
		chainsThisFrame = 0;
	}

	void StrandRenderer::Classify(Instance& a_instance, RE::BSRenderPass* a_pass, RE::BSGeometry* a_geometry)
	{
		a_instance = {};
		auto& geometryData = a_geometry->GetGeometryRuntimeData();
		a_instance.skinInstance = geometryData.skinInstance.get();
		a_instance.vertexCount = a_instance.skinInstance->skinPartition->vertexCount;

		auto* userData = a_geometry->GetUserData();
		auto* actor = userData ? userData->As<RE::Actor>() : nullptr;
		if (!actor)
			return;

		// Only hair cards: the hair-tint material with alpha. Beads, ties and other solid
		// pieces of a hair mesh keep their own look.
		if (!IsHairTintShader(a_pass) || !HasAlpha(a_geometry) || IsNamedNotHair(a_geometry))
			return;
		a_instance.blended = static_cast<const RE::NiAlphaProperty*>(a_geometry->GetGeometryRuntimeData().alphaProperty.get())->GetAlphaBlending();

		// Head parts: only the Hair type becomes strands. Brows, lashes and beards are hair
		// tinted too but stay cards. The Misc extra parts of a hair are its hairline (a scalp
		// cap that stays under the strands) or a second card layer of the same mesh.
		using HeadPartType = RE::BGSHeadPart::HeadPartType;
		const auto match = FindHeadPart(actor, a_geometry);
		const RE::BGSHeadPart* part = match.part;
		if (match.underFace) {
			if (part && part->type == HeadPartType::kHair)
				a_instance.isHair = true;
			else if (match.parent && match.parent->type == HeadPartType::kHair)
				a_instance.layer = true;
			else
				return;
		} else {
			// A wig can be missing from the active biped while changing views.
			// Require a worn model or explicit hair slot in addition to shader flags.
			const auto* model = FindWornModel(actor, a_geometry);
			if (model)
				a_instance.key.model = ToLower(model);
			else if (!HasHairSlot(a_instance.skinInstance))
				return;
			a_instance.isHair = true;
		}

		a_instance.signature = ShapeSignature(a_geometry, shapeSignatures);
		a_instance.diffuse = DiffuseKey(a_pass->shaderProperty);
		if (!a_instance.signature || a_instance.diffuse.empty()) {
			a_instance.isHair = a_instance.layer = false;
			return;
		}
		a_instance.actorId = actor->GetFormID();
		a_instance.isPlayer = actor->IsPlayerRef();
		a_instance.key.shape = a_geometry->name.c_str();
		a_instance.key.vertexCount = a_instance.vertexCount;
		a_instance.key.triangleCount = TriangleCount(a_instance.skinInstance->skinPartition.get());
		if (part) {
			a_instance.key.headPart = part->formEditorID.c_str();
			if (const char* model = part->GetModel())
				a_instance.key.model = ToLower(model);
		}

		// Hair shipped as two layers of one mesh (alpha-tested and blended copies): the first
		// seen becomes strands, the rest are hidden under it.
		if (a_instance.isHair) {
			for (const auto& [geometry, other] : instances) {
				if (other.get() != &a_instance && other->isHair && other->actorId == a_instance.actorId && other->signature == a_instance.signature &&
					other->diffuse == a_instance.diffuse && frame - other->lastSeenFrame <= 2) {
					a_instance.isHair = false;
					a_instance.layer = true;
					break;
				}
			}
		}

		// Hair split into several shapes on one texture converts as one: the first shape hosts. A copy
		// of the first shape stays its layer.
		const auto members = FindShapeGroup(actor, a_geometry, a_instance.signature, shapeSignatures);
		if (!members.empty() && members.front().geometry != a_geometry) {
			a_instance.hostSignature = members.front().signature;
			a_instance.isHair = a_instance.layer = false;
			a_instance.hosted = true;
		}
	}

	StrandRenderer::Instance* StrandRenderer::FindGroupHost(const Instance& a_hosted) const
	{
		if (!a_hosted.hostSignature)
			return nullptr;
		for (const auto& [geometry, other] : instances) {
			if (other->isHair && other->actorId == a_hosted.actorId && other->signature == a_hosted.hostSignature && other->diffuse == a_hosted.diffuse &&
				std::ranges::find(other->group, a_hosted.signature) != other->group.end())
				return other.get();
		}
		return nullptr;
	}

	bool StrandRenderer::HasMainHair(const Instance& a_instance) const
	{
		const uint64_t signature = a_instance.hosted ? a_instance.hostSignature : a_instance.signature;
		return std::ranges::any_of(instances, [&](const auto& item) {
			const auto& other = *item.second;
			return other.isHair && other.actorId == a_instance.actorId && other.signature == signature && other.diffuse == a_instance.diffuse && frame - other.lastSeenFrame <= 2;
		});
	}

	bool StrandRenderer::HostDrawsStrands(const Instance& a_hosted) const
	{
		const auto* host = FindGroupHost(a_hosted);
		return host && DrawsStrands(*host);
	}

	std::pair<RE::BSGeometry*, StrandRenderer::Instance*> StrandRenderer::FindStrandTwin(const Instance& a_layer) const
	{
		for (const auto& [geometry, other] : instances) {
			if (other->isHair && other->actorId == a_layer.actorId && other->signature == a_layer.signature && other->diffuse == a_layer.diffuse && DrawsStrands(*other))
				return { geometry, other.get() };
		}
		return { nullptr, nullptr };
	}

	bool StrandRenderer::TwinDrawsStrands(const Instance& a_layer) const
	{
		return FindStrandTwin(a_layer).second != nullptr;
	}

	bool StrandRenderer::DrawsTwin(const Instance& a_layer, const Instance& a_twin)
	{
		// KS Hairdos ship each hair as a blended mesh (alpha test 40) and an alpha-tested "Hl"
		// copy (alpha test 200). Drawn in the blended pass, the strands had no depth in the
		// prepass, so the shadow mask and every other screen-space pass built from it saw
		// whatever lay behind the hair, and they were lit forward rather than deferred.
		return !a_layer.blended && a_twin.blended && a_twin.converted && a_twin.asset && a_twin.asset->state == Asset::State::Ready;
	}

	bool StrandRenderer::DrawsStrands(const Instance& a_instance)
	{
		// Hair whose look was just switched to the game's own has no asset, though it drew strands a frame ago.
		return a_instance.asset && a_instance.drawThisFrame && a_instance.lastSkinnedFrame != UINT32_MAX && RenderFrame() - a_instance.lastSkinnedFrame <= 1;
	}

	void StrandRenderer::ResolveStyle(Instance& a_instance)
	{
		a_instance.styleGeneration = libraryGeneration;
		a_instance.edited = false;
		a_instance.paintedCurlFrom = 0;

		auto resolved = library.Resolve(a_instance.key);
		if (!resolved.authored)
			ScaleStyle(resolved.style, settings.scales);
		a_instance.style = std::move(resolved.style);
		a_instance.authored = resolved.authored;
		a_instance.source = std::move(resolved.source);
		if (auto it = overrides.find(a_instance.key.ToString()); it != overrides.end()) {
			a_instance.style = it->second;
			a_instance.edited = true;
		}
		const auto look = settings.look[static_cast<size_t>(a_instance.owner)];
		a_instance.converted = look != ActorLook::Game && a_instance.style.enabled && (a_instance.authored || a_instance.edited || settings.autoConvert);
		a_instance.chosen = a_instance.style;
		if (look == ActorLook::Cards)
			a_instance.style.look = HairLook::Cards;
		else if (look == ActorLook::Strands)
			a_instance.style.look = HairLook::Strands;
		else if (look == ActorLook::Generated)
			a_instance.style.look = HairLook::Generated;
		// A designer's strands have no cards: where cards are wanted the hair is converted.
		if (a_instance.style.look == HairLook::Cards)
			a_instance.style.asset.clear();
		// Strands are not generated for woven hair unasked; as cards it swings like any other.
		const bool unasked = a_instance.style.look == HairLook::Auto || (a_instance.style.look == HairLook::Generated && !a_instance.authored && !a_instance.edited);
		if (unasked && IsWovenName(a_instance.key.shape))
			a_instance.style.look = HairLook::Strands;
	}

	std::shared_ptr<StrandRenderer::Asset> StrandRenderer::RequestAsset(Instance& a_instance, RE::BSRenderPass* a_pass, RE::BSGeometry* a_geometry)
	{
		// The shapes converted with this one, as the scene has them now.
		auto* userData = a_geometry->GetUserData();
		auto* actor = userData ? userData->As<RE::Actor>() : nullptr;
		auto members = actor ? FindShapeGroup(actor, a_geometry, a_instance.signature, shapeSignatures) : std::vector<GroupMember>{};
		// A hair from a file has the shapes of its own model alone.
		if (!a_instance.style.asset.empty()) {
			std::erase_if(members, [](const GroupMember& a_member) { return a_member.extra; });
			if (members.size() < 2)
				members.clear();
		}
		// Strands are not generated for woven hair unasked (ResolveStyle).
		if (a_instance.style.look == HairLook::Generated) {
			std::erase_if(members, [](const GroupMember& a_member) { return a_member.extra && IsWovenName(a_member.name); });
			if (members.size() < 2)
				members.clear();
		}
		const bool carries = actor && a_instance.style.look != HairLook::Generated && a_instance.style.asset.empty();
		const auto ornaments = carries ? FindOrnaments(actor, a_geometry, a_instance.signature, members, shapeSignatures) : std::vector<GroupMember>{};
		std::erase_if(ornamentHosts, [&](const auto& item) { return item.second.hair == a_geometry; });
		for (uint32_t id = 0; id < ornaments.size(); ++id) {
			auto* geometry = ornaments[id].geometry;
			ornamentHosts[geometry] = { a_geometry, geometry->GetGeometryRuntimeData().skinInstance.get(), ornaments[id].vertexCount, id };
		}
		a_instance.group.clear();
		std::string shapes;
		for (const auto& member : members) {
			a_instance.group.push_back(member.signature);
			if (member.geometry != a_geometry)
				shapes += std::format(" + {} ({:016X})", member.name, member.signature);
		}
		const bool several = !shapes.empty();
		for (const auto& ornament : ornaments)
			shapes += std::format(" with {} ({:016X})", ornament.name, ornament.signature);
		// Locks take several times the cards' memory: only hair that shows them has them.
		const std::string key = std::format("{}{}#{}#{:016X}#{:016X}{}", a_instance.key.ToString(), shapes, a_instance.diffuse, a_instance.signature, a_instance.style.GenerationHash(), a_instance.style.look == HairLook::Strands ? "#locks" : a_instance.style.look == HairLook::Auto ? "#auto" :
																																																																						   "");
		if (auto it = assets.find(key); it != assets.end())
			return it->second;

		auto asset = std::make_shared<Asset>();
		asset->key = key;
		asset->serial = ++nextAssetSerial;
		asset->players = a_instance.isPlayer;
		asset->style = a_instance.style;
		asset->useCache = settings.useCache;
		asset->keep = !a_instance.edited;
		const auto renamed = [&](const std::string& a_name) { return !a_instance.key.headPart.empty() && _stricmp(a_name.c_str(), a_instance.key.headPart.c_str()) == 0; };
		asset->shapes.push_back({ a_instance.key.shape, a_instance.key.vertexCount, a_instance.key.triangleCount, renamed(a_instance.key.shape) });
		for (const auto& member : members) {
			if (member.geometry != a_geometry)
				asset->shapes.push_back({ member.name, member.vertexCount, member.triangleCount, renamed(member.name) });
		}
		asset->lastUsedFrame = frame;
		std::string error;
		bool extracted = ExtractHairMesh(a_geometry, asset->mesh, error);
		for (const auto& member : members) {
			if (!extracted || member.geometry == a_geometry)
				continue;
			HairMeshData mesh;
			extracted = ExtractHairMesh(member.geometry, mesh, error) &&
			            AppendShape(asset->mesh, a_geometry->GetGeometryRuntimeData().skinInstance.get(), mesh, member.geometry->GetGeometryRuntimeData().skinInstance.get(), error);
			if (!extracted)
				error = std::format("shape {}: {}", member.name, error);
		}
		if (!extracted) {
			asset->state = Asset::State::Failed;
			asset->error = error;
			logger::warn("[HairStrands] {}: cannot read the mesh: {}", key, error);
		} else {
			// In the hair's skin space and on its bones, as its own shapes are. One that cannot be stays as it is.
			for (const auto& ornament : ornaments) {
				HairMeshData mesh;
				auto& worn = asset->ornamentMeshes.emplace_back();
				if (!ExtractHairMesh(ornament.geometry, mesh, error) ||
					!AppendShape(worn, a_geometry->GetGeometryRuntimeData().skinInstance.get(), mesh, ornament.geometry->GetGeometryRuntimeData().skinInstance.get(), error)) {
					logger::info("[HairStrands] {}: {} does not go with it: {}", key, ornament.name, error);
					worn = {};
				}
			}
			if (several)
				logger::info("[HairStrands] {}: converting {} shapes on one texture together", key, members.size());
			// Hair loaded from a file needs the texture too: strands take their colour from it.
			const bool wantCoverage = asset->style.coverageThreshold > 0.0f || !asset->style.asset.empty();
			const bool coverage = wantCoverage && BeginCoverageReadback(a_pass, asset->readback, error);
			if (wantCoverage && !coverage)
				logger::info("[HairStrands] {}: {}; strands fill the whole cards", a_instance.key.ToString(), error);
			std::string flowError;
			const bool flow = asset->style.flowAxis == FlowAxis::Auto && BeginFlowReadback(a_pass, asset->flowReadback, flowError);
			if (!flowError.empty())
				logger::warn("[HairStrands] {}: flow map: {}; flow follows the texture", a_instance.key.ToString(), flowError);
			if (coverage || flow)
				asset->state = Asset::State::Readback;
			else
				jobQueue.insert(asset->players ? jobQueue.begin() : jobQueue.end(), asset);
		}
		assets.emplace(key, asset);
		return asset;
	}

	StrandRenderer::Instance* StrandRenderer::FindOrCreateInstance(RE::BSRenderPass* a_pass, RE::BSGeometry* a_geometry)
	{
		auto* skin = a_geometry->GetGeometryRuntimeData().skinInstance.get();
		auto& slot = instances[a_geometry];
		// A cached pointer can be a new geometry at a freed address: re-check what it skins.
		if (!slot || slot->skinInstance != skin || slot->vertexCount != skin->skinPartition->vertexCount) {
			slot = std::make_unique<Instance>();
			Classify(*slot, a_pass, a_geometry);
		}
		return slot.get();
	}

	StrandRenderer::ShaderVariant* StrandRenderer::FindVariant(uint32_t a_pixelDescriptor)
	{
		std::scoped_lock lock(variantMutex);
		auto it = variants.find(a_pixelDescriptor);
		return it != variants.end() && it->second->Ready() ? it->second.get() : nullptr;
	}

	StrandRenderer::ShaderVariant* StrandRenderer::GetVariant(uint32_t a_pixelDescriptor)
	{
		std::scoped_lock lock(variantMutex);
		if (auto it = variants.find(a_pixelDescriptor); it != variants.end())
			return it->second->Ready() ? it->second.get() : nullptr;

		auto* shader = globals::state->currentShader;
		if (!shader)
			return nullptr;

		// The strand variant is the hair's own permutation (same defines), so its pixel
		// shader matches every constant and resource the game binds for the hair.
		auto variant = std::make_shared<ShaderVariant>();
		variants.emplace(a_pixelDescriptor, variant);
		auto defines = ParseDefines(SIE::ShaderCache::GetDefinesString(*shader, a_pixelDescriptor));
		std::vector<std::pair<const char*, const char*>> macros;
		for (const auto& [name, value] : *defines)
			macros.emplace_back(name.c_str(), value.c_str());

		// The callbacks own the variant and the define strings until they run, so clearing
		// the variant map mid-compile is safe.
		globals::shaderCache->EnqueueStandaloneShaderCompile(kLightingShaderPath, "main", macros, SIE::ShaderCache::StandaloneShaderClass::Vertex,
			[variant, defines](ID3D11DeviceChild* a_shader) {
				variant->vs.attach(static_cast<ID3D11VertexShader*>(a_shader));
				variant->vsDone = true;
				if (!a_shader)
					logger::error("[HairStrands] Strand vertex shader failed to compile; this hair permutation keeps its cards");
			});
		globals::shaderCache->EnqueueStandaloneShaderCompile(kLightingShaderPath, "main", macros, SIE::ShaderCache::StandaloneShaderClass::Pixel,
			[variant, defines](ID3D11DeviceChild* a_shader) {
				variant->ps.attach(static_cast<ID3D11PixelShader*>(a_shader));
				variant->psDone = true;
				if (!a_shader)
					logger::error("[HairStrands] Strand pixel shader failed to compile; this hair permutation keeps its cards");
			});
		return nullptr;
	}

	StrandRenderer::ShaderVariant* StrandRenderer::GetCardVariant(uint32_t a_pixelDescriptor, bool a_locks)
	{
		std::scoped_lock lock(variantMutex);
		auto& known = cardVariants[a_locks];
		if (auto it = known.find(a_pixelDescriptor); it != known.end())
			return it->second->Ready() ? it->second.get() : nullptr;

		auto* shader = globals::state->currentShader;
		if (!shader)
			return nullptr;

		// The hair's own permutation, as the strands' (GetVariant): Lighting.hlsl's pixel shader
		// unchanged, so the cards shade as the game shades them; with HAIR_LOCKS, drawing single hairs on them.
		auto variant = std::make_shared<ShaderVariant>();
		known.emplace(a_pixelDescriptor, variant);
		auto defines = ParseDefines(SIE::ShaderCache::GetDefinesString(*shader, a_pixelDescriptor));
		std::vector<std::pair<const char*, const char*>> macros;
		for (const auto& [name, value] : *defines)
			macros.emplace_back(name.c_str(), value.c_str());
		if (a_locks)
			macros.emplace_back("HAIR_LOCKS", "");
		globals::shaderCache->EnqueueStandaloneShaderCompile(kCardShaderPath, "main", macros, SIE::ShaderCache::StandaloneShaderClass::Vertex,
			[variant, defines](ID3D11DeviceChild* a_shader) {
				variant->vs.attach(static_cast<ID3D11VertexShader*>(a_shader));
				variant->vsDone = true;
				if (!a_shader)
					logger::error("[HairStrands] Kept-card vertex shader failed to compile; braids and ties of this permutation are not drawn");
			});
		globals::shaderCache->EnqueueStandaloneShaderCompile(kCardShaderPath, "main", macros, SIE::ShaderCache::StandaloneShaderClass::Pixel,
			[variant, defines](ID3D11DeviceChild* a_shader) {
				variant->ps.attach(static_cast<ID3D11PixelShader*>(a_shader));
				variant->psDone = true;
				if (!a_shader)
					logger::error("[HairStrands] Kept-card pixel shader failed to compile; braids and ties of this permutation are not drawn");
			});
		return nullptr;
	}

	ID3D11PixelShader* StrandRenderer::GetCardDepthShader(bool a_locks)
	{
		std::scoped_lock lock(variantMutex);
		auto& known = cardDepth[a_locks];
		if (known)
			return known->psDone && known->ps ? known->ps.get() : nullptr;
		known = std::make_shared<ShaderVariant>();
		std::vector<std::pair<const char*, const char*>> macros;
		if (a_locks)
			macros.emplace_back("HAIR_LOCKS", "");
		globals::shaderCache->EnqueueStandaloneShaderCompile(kCardDepthShaderPath, "main", macros, SIE::ShaderCache::StandaloneShaderClass::Pixel,
			[variant = known](ID3D11DeviceChild* a_shader) {
				variant->ps.attach(static_cast<ID3D11PixelShader*>(a_shader));
				variant->psDone = true;
				if (!a_shader)
					logger::error("[HairStrands] Kept-card depth shader failed to compile; braids and ties are missing from the depth prepass");
			});
		return nullptr;
	}

	bool StrandRenderer::HasCardVariant(uint32_t a_pixelDescriptor, bool a_locks)
	{
		std::scoped_lock lock(variantMutex);
		const auto it = cardVariants[a_locks].find(a_pixelDescriptor);
		return it != cardVariants[a_locks].end() && it->second->Ready();
	}

	void StrandRenderer::TakeNewLooks()
	{
		if (std::exchange(newLooksFrame, RenderFrame()) == RenderFrame())
			return;
		for (auto& [geometry, instance] : instances)
			if (instance->nextAsset && instance->nextAsset->state == Asset::State::Ready)
				instance->asset = std::move(instance->nextAsset);
	}

	void StrandRenderer::SettleLook(Instance& a_instance)
	{
		if (a_instance.lookFrame == RenderFrame())
			return;
		a_instance.lookFrame = RenderFrame();
		const float end = settings.strandDistance * (a_instance.wantsLocks ? kLodHysteresis : 1.0f);
		a_instance.wantsLocks = a_instance.asset->locks && (a_instance.isPlayer || a_instance.distance <= end);
		a_instance.locks = a_instance.wantsLocks && HasCardVariant(a_instance.strandDescriptor, true) && GetCardDepthShader(true);
		a_instance.grownReady = a_instance.locks && a_instance.asset->grown && FindVariant(a_instance.grownDescriptor);
	}

	bool StrandRenderer::Simulates(const Instance& a_instance) const
	{
		const auto& asset = *a_instance.asset;
		return settings.physics && a_instance.style.simulate && a_instance.simWeight > 0.0f && asset.guideRest && asset.pointsPerStrand >= 3 && asset.seedingUsed != SeedMode::Area;
	}

	winrt::com_ptr<ID3D11ComputeShader> StrandRenderer::EnsureComputeShader(ComputeShader& a_slot, const wchar_t* a_path, const char* a_entry, const char* a_failure)
	{
		std::scoped_lock lock(computeShaderMutex);
		if (a_slot.shader || a_slot.requested || a_slot.failed)
			return a_slot.shader;
		a_slot.requested = true;
		globals::shaderCache->EnqueueComputeShaderCompile(a_path, a_entry, {}, [this, &a_slot, generation = a_slot.generation, a_failure](ID3D11ComputeShader* a_shader) {
			std::scoped_lock lock(computeShaderMutex);
			if (generation != a_slot.generation) {  // ClearShaders ran while this compiled
				if (a_shader)
					a_shader->Release();
				return;
			}
			if (a_shader) {
				a_slot.shader.attach(a_shader);
			} else {
				a_slot.failed = true;
				logger::error("[HairStrands] {}", a_failure);
			}
		});
		return nullptr;
	}

	bool StrandRenderer::EnsureSkinShader()
	{
		return EnsureComputeShader(skinShader, kSkinShaderPath, "main", kSkinShaderFailure) != nullptr;
	}

	BodySdfPrograms StrandRenderer::GetBodyPrograms()
	{
		BodySdfPrograms programs;
		programs.skin = EnsureComputeShader(bodySkinShader, kBodySdfShaderPath, "SkinVertices", kBodySdfShaderFailure);
		programs.splat = EnsureComputeShader(bodySplatShader, kBodySdfShaderPath, "Splat", kBodySdfShaderFailure);
		programs.finalize = EnsureComputeShader(bodyFinalizeShader, kBodySdfShaderPath, "Finalize", kBodySdfShaderFailure);
		programs.finalizeSheet = EnsureComputeShader(sheetFinalizeShader, kBodySdfShaderPath, "FinalizeSheet", kBodySdfShaderFailure);
		return programs;
	}

	bool StrandRenderer::EnsureInstanceBuffers(Instance& a_instance)
	{
		// Strands that carry the cards are not drawn: their simulation is all that is wanted of them.
		const uint32_t points = a_instance.asset->carried && !a_instance.asset->grown ? 0 : a_instance.asset->strandCount * a_instance.asset->pointsPerStrand;
		const uint32_t cards = a_instance.asset->moverCount;
		if ((a_instance.skinned || points == 0) && a_instance.skinnedCapacity == points && (a_instance.movedCards || cards == 0) && a_instance.movedCardCapacity == cards && drawCB)
			return true;
		// Cards alone change size with the look, and the simulation goes on over that.
		if (a_instance.skinnedCapacity != points)
			a_instance.previousAbsolute.clear();
		a_instance.skinned.reset();
		a_instance.skinnedCapacity = 0;
		a_instance.movedCards.reset();
		a_instance.movedCardCapacity = 0;
		a_instance.cardHistory = false;
		try {
			// A hair kept wholly as cards has no strands to skin.
			if (points > 0) {
				a_instance.skinned = std::make_unique<Buffer>(StructuredDesc(sizeof(SkinnedPoint), points, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0), nullptr, "HairStrands::SkinnedPoints");
				a_instance.skinned->CreateSRV(BufferSRVDesc(points));
				a_instance.skinned->CreateUAV(BufferUAVDesc(points));
			}
			a_instance.skinnedCapacity = points;
			if (cards > 0) {
				a_instance.movedCards = std::make_unique<Buffer>(StructuredDesc(sizeof(MovedCard), cards, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0), nullptr, "HairStrands::MovedCards");
				a_instance.movedCards->CreateSRV(BufferSRVDesc(cards));
				a_instance.movedCards->CreateUAV(BufferUAVDesc(cards));
			}
			a_instance.movedCardCapacity = cards;
			if (!cardCB)
				cardCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<CardDrawCB>(), "HairStrands::CardDrawCB");
			if (!drawCB)
				drawCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<StrandDrawCB>(), "HairStrands::StrandDrawCB");
			if (!skinCB)
				skinCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<SkinCB>(), "HairStrands::SkinCB");
			if (!cardFieldCB)
				cardFieldCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<CardFieldCB>(), "HairStrands::CardFieldCB");
		} catch (const std::exception& e) {
			a_instance.skinned.reset();
			a_instance.skinnedCapacity = 0;
			a_instance.movedCards.reset();
			a_instance.movedCardCapacity = 0;
			logger::error("[HairStrands] Could not create the strand buffers: {}", e.what());
			return false;
		}
		return true;
	}

	bool StrandRenderer::UpdateLod(Instance& a_instance, RE::BSGeometry* a_geometry)
	{
		auto& shadowState = globals::game::shadowState->GetRuntimeData();
		const float3 eye = ToFloat3(shadowState.posAdjust.getEye());
		a_instance.distance = (ToFloat3(a_geometry->worldBound.center) - eye).Length();

		// Past the LOD end the cards take over (with a little hysteresis against flicker).
		const float end = settings.lodEnd * (a_instance.lodActive ? kLodHysteresis : 1.0f);
		a_instance.lodActive = a_instance.distance <= end;
		if (!a_instance.lodActive || !a_instance.allowed)
			return false;
		a_instance.simWeight = settings.physics ? 1.0f - Smoothstep(settings.physicsDistance * kSimFadeStart, settings.physicsDistance, a_instance.distance) : 0.0f;

		const auto& asset = *a_instance.asset;
		const auto& style = a_instance.style;
		const float proj11 = std::abs(shadowState.cameraData.getEye().projMat.m[1][1]);
		const auto* graphicsState = globals::game::graphicsState;
		const float renderHeight = Util::ConvertToDynamic(float2(static_cast<float>(graphicsState->screenWidth), static_cast<float>(graphicsState->screenHeight)), true).y;
		const float pixelsPerUnitAtOne = 0.5f * renderHeight * std::max(proj11, 1e-3f);
		a_instance.pixelsPerUnit = pixelsPerUnitAtOne / std::max(a_instance.distance, 1.0f);
		if (asset.carried) {
			a_instance.activeStrands = 0;
			// Strands narrower than so many pixels are drawn wider, and as many fewer of them.
			const float total = static_cast<float>(asset.strandIndexEnds.size()), full = std::clamp(kDrawnStrands * style.fullness, 0.0f, 1.0f);
			const float shown = std::clamp(asset.cardStrandWidth * a_instance.pixelsPerUnit / std::max(settings.lockPixels, 0.1f), 1.0f / kWidestStrand, 1.0f);
			a_instance.cardStrands = static_cast<uint32_t>(std::lround(total * full * shown));
			a_instance.cardStrandWidth = 1.0f / shown;
			a_instance.leastStrandWidth = kStrandPixels / pixelsPerUnitAtOne;
			if (!asset.grown)
				return true;
			// With distance the cards alone remain: they give way less, and to fewer strands.
			a_instance.cardStrands = 0;
			const float close = a_instance.isPlayer ? 1.0f : 1.0f - Smoothstep(settings.strandDistance * kGrownFadeStart, settings.strandDistance, a_instance.distance);
			a_instance.cardsGiveWay = close * std::min(a_instance.budgetScale * style.fullness / kGrownLeastShare, 1.0f) * std::min(style.spread, 1.0f);
			if (!a_instance.grownReady || a_instance.cardsGiveWay <= 0.0f) {
				a_instance.cardsGiveWay = 0.0f;
				return true;
			}
		}
		const float thinned = std::min(settings.strandDistance, settings.lodEnd);
		const float fade = Smoothstep(std::min(settings.lodStart, thinned), thinned, a_instance.distance);
		a_instance.previousWidthScale = a_instance.widthScale;
		a_instance.previousMinWidthPerDistance = a_instance.minWidthPerDistance;

		// Fewer, wider strands with distance: coverage (count x width) stays about the same.
		float fraction = std::clamp(std::lerp(1.0f, settings.minStrandFraction, fade) * settings.densityScale * a_instance.budgetScale, 1e-3f, 1.0f);
		float widthScale = std::min(1.0f / fraction, settings.maxWidthScale);
		if (asset.grown) {
			// Fuller hair has thicker strands, thinner hair fewer.
			fraction *= std::min(style.fullness, 1.0f);
			widthScale *= std::max(style.fullness, 1.0f);
		}

		// Strands thinner than the pixel floor are widened by the vertex shader anyway; draw
		// correspondingly fewer so the hair does not thicken with distance. The floor is in
		// rendered pixels: with an upscaler an output pixel is a fraction of one, and strands
		// that thin alias into a faint, see-through fuzz after temporal resolve.
		a_instance.minWidthPerDistance = settings.minPixelWidth / pixelsPerUnitAtOne;
		const float floorWidth = a_instance.minWidthPerDistance * std::max(a_instance.distance, 1.0f);
		const float rootWidth = style.rootWidth * widthScale;
		if (rootWidth < floorWidth)
			fraction *= rootWidth / floorWidth;

		const uint32_t total = asset.strandCount;
		a_instance.activeStrands = std::clamp(static_cast<uint32_t>(std::lround(total * fraction)), std::min(kMinDrawnStrands, total), total);
		a_instance.widthScale = widthScale;

		// Enough render points per segment for the curls and waves up close, one far away.
		const float spacing = asset.averageLength / std::max(static_cast<float>(asset.pointsPerStrand) - 1.0f, 1.0f);
		float wanted = 2.0f;
		if (style.curlRadius > 0.0f)
			wanted = std::max(wanted, std::ceil(spacing * 8.0f / style.curlLength));
		if (style.waveAmplitude > 0.0f)
			wanted = std::max(wanted, std::ceil(spacing * 6.0f / style.waveLength));
		a_instance.subdivisions = std::clamp(static_cast<uint32_t>(std::lround(std::lerp(wanted, 1.0f, fade))), 1u, std::max(settings.maxSubdivisions, 1u));
		return true;
	}

	bool StrandRenderer::Skin(Instance& a_instance, RE::NiSkinInstance* a_skin)
	{
		auto* skinData = a_skin->skinData.get();
		const uint32_t bones = skinData->GetBoneCount();
		if (bones == 0 || !a_skin->boneWorldTransforms)
			return false;

		auto& shadowState = globals::game::shadowState->GetRuntimeData();
		const float3 eye = ToFloat3(shadowState.posAdjust.getEye());
		const float3 previousEye = ToFloat3(shadowState.previousPosAdjust.getEye());

		// Skin-to-world per bone, as the game skins the cards: bone world x skin-to-bone.
		std::vector<float4> absolute(bones * 3);
		for (uint32_t b = 0; b < bones; ++b) {
			const RE::NiTransform* world = a_skin->boneWorldTransforms[b];
			if (!world && a_skin->bones && a_skin->bones[b])
				world = &a_skin->bones[b]->world;
			const RE::NiTransform m = world ? (*world) * skinData->GetBoneDataSkinToBone(b) : skinData->GetBoneDataSkinToBone(b);
			const float translate[3] = { m.translate.x, m.translate.y, m.translate.z };
			for (int r = 0; r < 3; ++r)
				absolute[b * 3 + r] = { m.rotate.entry[r][0] * m.scale, m.rotate.entry[r][1] * m.scale, m.rotate.entry[r][2] * m.scale, translate[r] };
		}
		// Bones a physics mod gives the hair to swing on: simulated here instead, it goes with the head.
		// All of the hair does, what holds still in it too, or that would go on shaking with them.
		if (const int32_t head = a_instance.asset->headBone; Simulates(a_instance) && head >= 0 && static_cast<uint32_t>(head) < bones && a_skin->bones) {
			const float rigid = (1.0f - settings.physicsBones) * a_instance.simWeight;
			a_instance.physicsHair = std::any_of(a_skin->bones, a_skin->bones + bones, [](const RE::NiAVObject* a_bone) { return a_bone && IsHairPhysicsBone(a_bone->name.c_str()); });
			for (uint32_t b = 0; b < bones; ++b)
				if (a_skin->bones[b] && !IsSkeletonBone(a_skin->bones[b]->name.c_str()))
					for (int r = 0; r < 3; ++r)
						absolute[b * 3 + r] = float4::Lerp(absolute[b * 3 + r], absolute[head * 3 + r], rigid);
		}

		if (settings.physics && settings.collision && a_instance.style.simulate && a_instance.simWeight > 0.0f)
			GatherColliders(a_instance, a_skin, absolute, bones);
		// Hanging braids: their chains' joints join the palette as bones after the skin instance's.
		const uint32_t paletteBones = SimulateChains(a_instance, absolute, bones, eye);

		// Last frame's palette gives the motion vectors; without one (first frame, or a gap)
		// the hair moves only with the camera this frame.
		const bool havePrevious = a_instance.previousAbsolute.size() == absolute.size() && a_instance.previousFrame + 1 == RenderFrame();
		const auto& previous = havePrevious ? a_instance.previousAbsolute : absolute;
		const float eyeRows[3] = { eye.x, eye.y, eye.z };
		const float previousEyeRows[3] = { previousEye.x, previousEye.y, previousEye.z };
		a_instance.paletteData.resize(paletteBones * 6);
		for (uint32_t i = 0; i < paletteBones * 3; ++i) {
			a_instance.paletteData[i] = absolute[i];
			a_instance.paletteData[i].w -= eyeRows[i % 3];
			a_instance.paletteData[paletteBones * 3 + i] = previous[i];
			a_instance.paletteData[paletteBones * 3 + i].w -= previousEyeRows[i % 3];
		}
		const auto skinProgram = EnsureComputeShader(skinShader, kSkinShaderPath, "main", kSkinShaderFailure);
		const auto cardProgram = EnsureComputeShader(cardSkinShader, kCardSkinShaderPath, "main", kCardSkinShaderFailure);
		if (!skinProgram || !cardProgram)
			return false;
		const bool haveStrands = a_instance.skinned && a_instance.asset->restPoints && a_instance.asset->strandInfo;

		auto* context = globals::d3d::context;
		try {
			if (!a_instance.palette || a_instance.paletteBones != paletteBones) {
				a_instance.palette = std::make_unique<Buffer>(StructuredDesc(sizeof(float4), paletteBones * 6, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE), nullptr, "HairStrands::BonePalette");
				a_instance.palette->CreateSRV(BufferSRVDesc(paletteBones * 6));
				a_instance.paletteBones = paletteBones;
			}
		} catch (const std::exception& e) {
			a_instance.palette.reset();
			logger::error("[HairStrands] Could not create the bone palette: {}", e.what());
			return false;
		}
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(context->Map(a_instance.palette->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
			return false;
		std::memcpy(mapped.pData, a_instance.paletteData.data(), a_instance.paletteData.size() * sizeof(float4));
		context->Unmap(a_instance.palette->resource.get(), 0);

		// The palette is on the GPU: from here on the frame is skinned.
		SkinCB cb{};
		cb.pointCount = a_instance.activeStrands * a_instance.asset->pointsPerStrand;
		cb.boneCount = paletteBones;
		cb.pointsPerStrand = a_instance.asset->pointsPerStrand;
		cb.guideCount = a_instance.asset->guideCount;
		cb.guidePoints = a_instance.asset->guidePointCount;
		cb.frameTime = simFrame.deltaTime;
		// The prefix drawn last frame still holds its final contact-corrected
		// positions. A new asset, camera discontinuity or buffer loses that history.
		const bool haveHistory = havePrevious && a_instance.historySerial == a_instance.asset->serial && a_instance.skinEye == previousEye;
		if (haveHistory) {
			cb.historyPoints = std::min(cb.pointCount, a_instance.historyPoints);
		} else {
			a_instance.previousWidthScale = a_instance.widthScale;
			a_instance.previousMinWidthPerDistance = a_instance.minWidthPerDistance;
		}
		a_instance.historyPoints = 0;
		const auto simProgram = settings.physics && a_instance.asset->restPoints && (cb.pointCount > 0 || a_instance.asset->carried) ? EnsureComputeShader(simShader, kSimShaderPath, "main", kSimShaderFailure) : nullptr;
		// What it leaves the hair with is drawn next frame, when all hair has been simulated together
		// (RunSimulations); this frame's draw goes by the last one's.
		const bool simulate = simProgram && QueueSimulation(a_instance, absolute, eye, previousEye, cb);
		if (!simulate) {
			a_instance.queued.reset();
			a_instance.lastSimFrame = UINT32_MAX;
			// Physics off for this hair: free its guide state. Past the physics distance it is kept.
			if (!settings.physics || !a_instance.style.simulate) {
				a_instance.guideState.reset();
				a_instance.guideJoints.reset();
				a_instance.guideGrid.reset();
				a_instance.guideCapacity = 0;
			}
		}
		a_instance.previousAbsolute = std::move(absolute);
		a_instance.previousFrame = RenderFrame();

		a_instance.skinEye = eye;
		a_instance.skinPreviousEye = previousEye;
		const bool skinStrands = haveStrands && cb.pointCount > 0;
		if (!skinStrands && !a_instance.movedCards)
			return true;

		const auto& asset = *a_instance.asset;
		const ComputeBindings bindings;  // mid-pass dispatches: every compute binding is put back
		const bool follow = simulate && (cb.flags & SkinCB::kFollow);
		BodyFieldView body;
		if (follow && a_instance.queued->wantsBody && bodyCollision->View(a_instance.actorId, eye, body))
			SetBody(cb, body);
		CardFieldView cards;
		if (follow && a_instance.queued->cards.mesh && a_instance.cardField.View(a_instance.queued->cards, cards)) {
			cb.flags |= SkinCB::kCardField;
			cardFieldCB->Update(cards.constants);
		}
		skinCB->Update(cb);

		ID3D11Buffer* cbBuffers[2] = { skinCB->CB(), cardFieldCB->CB() };
		ID3D11ShaderResourceView* headField = (cb.flags & SkinCB::kHeadField) ? a_instance.headField->srv.get() : nullptr;
		ID3D11ShaderResourceView* srvs[ComputeBindings::kSRVs] = { asset.restPoints ? asset.restPoints->srv.get() : nullptr, a_instance.palette->srv.get(), asset.strandInfo ? asset.strandInfo->srv.get() : nullptr, nullptr, headField,
			body.motion, body.surface, cards.motion, cards.surface, nullptr, asset.cardMovers ? asset.cardMovers->srv.get() : nullptr };
		context->CSSetConstantBuffers(0, 2, cbBuffers);
		context->CSSetShaderResources(0, ComputeBindings::kSRVs, srvs);
		context->CSSetSamplers(0, 1, &body.sampler);
		globals::profiler->BeginPass("HairStrands::Skinning");
		if (skinStrands) {
			ID3D11UnorderedAccessView* skinnedUAV = a_instance.skinned->uav.get();
			context->CSSetUnorderedAccessViews(0, 1, &skinnedUAV, nullptr);
			ID3D11ShaderResourceView* guides = follow ? a_instance.guideState->srv.get() : nullptr;
			context->CSSetShaderResources(3, 1, &guides);
			context->CSSetShader(skinProgram.get(), nullptr, 0);
			const uint32_t skinThreads = follow ? a_instance.activeStrands : cb.pointCount;
			context->Dispatch((skinThreads + 63) / 64, 1, 1);
			a_instance.historyPoints = cb.pointCount;
		}
		if (a_instance.movedCards) {
			// The cards and what is worn on them, or what is worn and the locks.
			const uint32_t part = a_instance.locks ? 1 : 0;
			const bool cardHistory = haveHistory && a_instance.cardHistory && a_instance.cardHistoryPart == part;
			ID3D11UnorderedAccessView* cardUAV = a_instance.movedCards->uav.get();
			context->CSSetUnorderedAccessViews(0, 1, &cardUAV, nullptr);
			ID3D11ShaderResourceView* joints = follow ? a_instance.guideJoints->srv.get() : nullptr;
			context->CSSetShaderResources(3, 1, &joints);
			ID3D11ShaderResourceView* guideRest = follow ? asset.guideRest->srv.get() : nullptr;
			context->CSSetShaderResources(0, 1, &guideRest);
			context->CSSetShader(cardProgram.get(), nullptr, 0);
			const auto move = [&](uint32_t a_first, uint32_t a_end) {
				if (a_first >= a_end)
					return;
				cb.firstPoint = a_first;
				cb.pointCount = a_end;
				cb.historyPoints = cardHistory ? a_end : 0;
				skinCB->Update(cb);
				context->Dispatch((a_end - a_first + 63) / 64, 1, 1);
			};
			move(a_instance.locks ? asset.ornamentFirstMover : 0, a_instance.locks ? asset.moverCount : asset.lockFirstMover);
			a_instance.cardHistory = true;
			a_instance.cardHistoryPart = part;
		}
		a_instance.historySerial = asset.serial;
		globals::profiler->EndPass();
		return true;
	}

	void StrandRenderer::SetBody(SkinCB& o_cb, const BodyFieldView& a_body)
	{
		o_cb.flags |= SkinCB::kBodyField | (a_body.motion ? SkinCB::kBodyMoves : 0u);
		std::ranges::copy(a_body.toGrid, o_cb.bodyToGrid);
		o_cb.bodyGridSize = a_body.size;
		o_cb.bodyTexel = a_body.texel;
		o_cb.bodyMotionTexel = a_body.motionTexel;
		o_cb.bodyTrust = a_body.trust;
		std::ranges::copy(a_body.rootMove, o_cb.bodyRootMove);
	}

	void StrandRenderer::RunSimulations()
	{
		struct Simulation
		{
			Instance& instance;
			Instance::Queued queued;
			BodyFieldView body;
			CardFieldView cards;
			uint32_t steps = 1;  // dispatches: one without any draws the guides between steps
		};
		std::vector<Simulation> simulations;
		const auto program = EnsureComputeShader(simShader, kSimShaderPath, "main", kSimShaderFailure);
		for (auto& [geometry, instance] : instances) {
			if (instance->queued && instance->guideState && program)
				simulations.push_back({ *instance, std::move(*instance->queued) });
			instance->queued.reset();
		}
		if (simulations.empty())
			return;
		auto* context = globals::d3d::context;
		const ComputeBindings bindings;

		// What they collide with first: the actors' bodies, and the cards hair keeps.
		bodyCollision->Build(fieldBuilder);
		for (auto& sim : simulations)
			if (sim.queued.cards.mesh && sim.instance.cardField.Build(sim.queued.cards, fieldBuilder))
				++cardFieldsBuilt;
		fieldBuilder.Run(GetBodyPrograms());

		const auto gridProgram = EnsureComputeShader(gridShader, kGridShaderPath, "main", kGridShaderFailure);
		uint32_t steps = 1;
		for (auto& sim : simulations) {
			auto& cb = sim.queued.constants;
			auto& instance = sim.instance;
			if (sim.queued.wantsBody) {
				if (bodyCollision->View(instance.actorId, sim.queued.eye, sim.body)) {
					SetBody(cb, sim.body);
					// Hair met the body late (its collision mesh takes some frames to build): it starts again, over it.
					if (!std::exchange(instance.metBody, true))
						cb.flags |= SkinCB::kReset;
				} else {
					cb.colliderCount = instance.colliderCount;
				}
			}
			if (sim.queued.cards.mesh && instance.cardField.View(sim.queued.cards, sim.cards))
				cb.flags |= SkinCB::kCardField;
			// Imported .skhair files can exceed the generator limit used for the grid's fixed-point sums.
			if (settings.collision && !settings.simpleCollision && gridProgram && cb.steps && !(cb.flags & SkinCB::kReset) && cb.cohesion > 0.0f && cb.guideCount > 1 &&
				cb.guideCount <= CardsToStrands::Limits::kMaxGuides && EnsureGuideGrid(instance))
				cb.flags |= SkinCB::kGrid;
			sim.steps = cb.flags & SkinCB::kReset ? 1 : std::max(cb.steps, 1u);
			// Strands grown under cards that hide them (UpdateLod) are left out, and start over when they are wanted again.
			cb.firstPoint = instance.activeStrands > 0 ? 0 : sim.queued.asset->grown;
			cb.historyPoints = std::exchange(instance.firstGuide, cb.firstPoint);
			steps = std::max(steps, sim.steps);
		}

		// Then a step of all of them at a time. Those of one pass write to nothing another of it uses, so
		// the GPU works on them side by side: a crowd takes little longer than one.
		globals::profiler->BeginPass("HairStrands::Simulation");
		for (uint32_t step = 0; step < steps; ++step) {
			const auto each = [&](bool a_grid, auto&& a_run) {
				for (auto& sim : simulations)
					if (step < sim.steps && (!a_grid || (sim.queued.constants.flags & SkinCB::kGrid)))
						a_run(sim);
				ID3D11UnorderedAccessView* noUAVs[2]{};
				context->CSSetUnorderedAccessViews(0, 2, noUAVs, nullptr);
				ID3D11ShaderResourceView* noSRVs[ComputeBindings::kSRVs]{};
				context->CSSetShaderResources(0, ComputeBindings::kSRVs, noSRVs);
			};
			const auto bind = [&](Simulation& a_sim) {
				skinCB->Update(a_sim.queued.constants);
				cardFieldCB->Update(a_sim.cards.constants);
				ID3D11Buffer* buffers[2] = { skinCB->CB(), cardFieldCB->CB() };
				context->CSSetConstantBuffers(0, 2, buffers);
			};
			for (auto& sim : simulations) {
				if (step > 0) {
					// The state is this camera's from the first dispatch on.
					sim.queued.constants.step = step;
					sim.queued.constants.eyeShift = float3();
				}
			}
			each(true, [&](Simulation& a_sim) {
				constexpr UINT zero[4]{};
				context->ClearUnorderedAccessViewUint(a_sim.instance.guideGrid->uav.get(), zero);
			});
			if (gridProgram)
				context->CSSetShader(gridProgram.get(), nullptr, 0);
			each(true, [&](Simulation& a_sim) {
				bind(a_sim);
				const auto& asset = *a_sim.queued.asset;
				ID3D11UnorderedAccessView* grid = a_sim.instance.guideGrid->uav.get();
				context->CSSetUnorderedAccessViews(0, 1, &grid, nullptr);
				ID3D11ShaderResourceView* srvs[4] = { asset.guideRest->srv.get(), a_sim.instance.palette->srv.get(), asset.strandInfo->srv.get(), a_sim.instance.guideState->srv.get() };
				context->CSSetShaderResources(0, 4, srvs);
				// What carries cards goes with the strands grown under them, and does not hold those back.
				const auto& cb = a_sim.queued.constants;
				const uint32_t guides = cb.firstPoint == 0 && asset.grown > 0 ? asset.grown : cb.guideCount - cb.firstPoint;
				context->Dispatch((guides * cb.guidePoints + 63) / 64, 1, 1);
			});
			context->CSSetShader(program.get(), nullptr, 0);
			each(false, [&](Simulation& a_sim) {
				bind(a_sim);
				const auto& asset = *a_sim.queued.asset;
				auto& instance = a_sim.instance;
				const uint32_t flags = a_sim.queued.constants.flags;
				ID3D11UnorderedAccessView* uavs[2] = { instance.guideState->uav.get(), instance.guideJoints->uav.get() };
				context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
				ID3D11ShaderResourceView* srvs[10] = { asset.guideRest->srv.get(), instance.palette->srv.get(), asset.strandInfo->srv.get(), nullptr, (flags & SkinCB::kHeadField) ? instance.headField->srv.get() : nullptr,
					a_sim.body.motion, a_sim.body.surface, a_sim.cards.motion, a_sim.cards.surface, (flags & SkinCB::kGrid) ? instance.guideGrid->srv.get() : nullptr };
				context->CSSetShaderResources(0, 10, srvs);
				context->CSSetSamplers(0, 1, &a_sim.body.sampler);
				// One guide per thread.
				context->Dispatch((a_sim.queued.constants.guideCount - a_sim.queued.constants.firstPoint + 31) / 32, 1, 1);
			});
		}
		globals::profiler->EndPass();
		fieldBuilder.Finish();

		for (auto& sim : simulations) {
			sim.instance.simEye = sim.queued.eye;
			sim.instance.lastSimFrame = sim.queued.frame;
			sim.instance.simAssetSerial = sim.queued.asset->serial;
			++simulatedThisFrame;
			guidesThisFrame += sim.queued.constants.guideCount - sim.queued.constants.firstPoint;
		}
	}

	bool StrandRenderer::EnsureGuideGrid(Instance& a_instance)
	{
		if (a_instance.guideGrid || gridAllocationFailed)
			return a_instance.guideGrid != nullptr;
		try {
			auto grid = std::make_unique<Buffer>(StructuredDesc(kGridStride, kGridCells, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0), nullptr, "HairStrands::GuideGrid");
			grid->CreateSRV(BufferSRVDesc(kGridCells));
			grid->CreateUAV(BufferUAVDesc(kGridCells));
			a_instance.guideGrid = std::move(grid);
		} catch (const std::exception& e) {
			gridAllocationFailed = true;
			logger::error("[HairStrands] Guides will simulate independently: {}", e.what());
		}
		return a_instance.guideGrid != nullptr;
	}

	uint32_t StrandRenderer::SimulateChains(Instance& a_instance, std::vector<float4>& io_palette, uint32_t a_bones, const float3& a_eye)
	{
		const auto& asset = *a_instance.asset;
		if (asset.chainBoneCount == 0 || asset.chains.empty())
			return a_bones;
		// The chains' bones follow the skin instance's (generation numbered them after the mesh's
		// bones, which are the skin instance's).
		const uint32_t base = std::max(a_bones, asset.chainBoneBase);
		const uint32_t total = base + asset.chainBoneCount;
		io_palette.resize(static_cast<size_t>(total) * 3);
		for (uint32_t b = a_bones; b < base; ++b)
			for (int r = 0; r < 3; ++r)
				io_palette[b * 3 + r] = io_palette[r];

		const auto parentRows = [&](const std::vector<float4>& a_rows, int32_t a_bone, const float3& a_origin) {
			CardsToStrands::Affine affine;
			const uint32_t bone = a_bone >= 0 && static_cast<uint32_t>(a_bone) < a_bones ? static_cast<uint32_t>(a_bone) : 0;
			const float origin[3] = { a_origin.x, a_origin.y, a_origin.z };
			for (int r = 0; r < 3; ++r) {
				const float4& row = a_rows[bone * 3 + r];
				affine.rows[r] = { row.x, row.y, row.z, row.w - origin[r] };
			}
			return affine;
		};
		const auto toRows = [&](const CardsToStrands::Affine& a_bone, uint32_t a_index) {
			const float origin[3] = { a_eye.x, a_eye.y, a_eye.z };
			for (int r = 0; r < 3; ++r)
				io_palette[a_index * 3 + r] = { a_bone.rows[r][0], a_bone.rows[r][1], a_bone.rows[r][2], a_bone.rows[r][3] + origin[r] };
		};

		// Restart with the asset, after a gap, or on a teleport; the state is kept relative to the
		// camera it was stepped with.
		const bool reset = a_instance.chainSims.size() != asset.chains.size() || a_instance.chainSerial != asset.serial || a_instance.lastChainFrame == UINT32_MAX ||
		                   RenderFrame() - a_instance.lastChainFrame > kMaxSimGapFrames;
		if (reset) {
			a_instance.chainSims.assign(asset.chains.size(), {});
			a_instance.chainSerial = asset.serial;
			for (size_t c = 0; c < asset.chains.size(); ++c)
				a_instance.chainSims[c].Reset(asset.chains[c], parentRows(io_palette, asset.chains[c].parentBone, a_eye));
		} else {
			const float3 shift = a_instance.chainEye - a_eye;
			for (auto& sim : a_instance.chainSims)
				sim.Translate({ shift.x, shift.y, shift.z });
		}
		a_instance.chainEye = a_eye;
		a_instance.lastChainFrame = RenderFrame();

		// The strands' clock: this frame's steps, each with the parent bone where it is at the step's
		// end (between last frame's pose and this frame's). Physics off or out of range: at rest.
		const bool simulate = settings.physics && a_instance.style.simulate && a_instance.simWeight > 0.0f;
		const bool havePrevious = a_instance.previousAbsolute.size() >= static_cast<size_t>(a_bones) * 3 && a_instance.previousFrame + 1 == RenderFrame();
		CardsToStrands::ChainSettings chainSettings;
		chainSettings.gravity = a_instance.style.braidGravity;
		chainSettings.damping = a_instance.style.braidDamping;
		chainSettings.stiffness = a_instance.style.braidStiffness;
		chainSettings.inertia = a_instance.style.braidInertia;
		const float3 chainWind = wind * a_instance.style.windResponse;
		std::vector<CardsToStrands::Capsule> colliders, previousColliders;  // over the frame, camera-relative
		if (simulate && simFrame.steps > 0 && settings.collision) {
			// The head (a sphere) and the body's bone capsules.
			if (a_instance.headField) {
				const uint32_t frameBone = asset.headBone >= 0 && static_cast<uint32_t>(asset.headBone) < a_bones ? static_cast<uint32_t>(asset.headBone) : 0;
				const auto sphere = [&](const std::vector<float4>& a_rows) {
					const CardsToStrands::Vec3 centre = parentRows(a_rows, static_cast<int32_t>(frameBone), a_eye).Apply({ asset.headCentre.x, asset.headCentre.y, asset.headCentre.z });
					const float4* rows = &a_rows[frameBone * 3];
					return CardsToStrands::Capsule{ centre, centre, asset.headRadius * float3(rows[0].x, rows[1].x, rows[2].x).Length() };
				};
				colliders.push_back(sphere(io_palette));
				previousColliders.push_back(sphere(havePrevious ? a_instance.previousAbsolute : io_palette));
			}
			const auto capsule = [&](const std::array<float4, kMaxColliders * 2>& a_from, uint32_t a_index) {
				const float4 &a = a_from[a_index * 2], &b = a_from[a_index * 2 + 1];
				return CardsToStrands::Capsule{ { a.x - a_eye.x, a.y - a_eye.y, a.z - a_eye.z }, { b.x - a_eye.x, b.y - a_eye.y, b.z - a_eye.z }, a.w };
			};
			for (uint32_t k = 0; k < a_instance.colliderCount; ++k) {
				colliders.push_back(capsule(a_instance.colliders, k));
				previousColliders.push_back(capsule(a_instance.previousColliders, k));
			}
		}
		// The colliders a_f of the way through the frame.
		const auto collidersAt = [&](float a_f) {
			std::vector<CardsToStrands::Capsule> at(colliders.size());
			for (size_t k = 0; k < at.size(); ++k)
				at[k] = { CardsToStrands::Vec3::Lerp(previousColliders[k].a, colliders[k].a, a_f), CardsToStrands::Vec3::Lerp(previousColliders[k].b, colliders[k].b, a_f), colliders[k].radius };
			return at;
		};
		std::vector<CardsToStrands::Affine> jointBones;
		uint32_t next = base;
		for (size_t c = 0; c < asset.chains.size(); ++c) {
			const auto& chain = asset.chains[c];
			const CardsToStrands::Affine parent = parentRows(io_palette, chain.parentBone, a_eye);
			auto& sim = a_instance.chainSims[c];
			// A root that jumps (a teleport, a loading screen) restarts its chain.
			if (sim.Started() && (sim.Joints()[0] - parent.Apply(chain.joints[0])).Length() > std::max(kTeleportDistance, kTeleportSpeed * simFrame.deltaTime))
				sim.Reset(chain, parent);
			if (simulate) {
				const CardsToStrands::Affine before = havePrevious ? parentRows(a_instance.previousAbsolute, chain.parentBone, a_eye) : parent;
				for (uint32_t step = 0; step < simFrame.steps; ++step) {
					// Where the parent bone is at the step's end: last frame's pose blended to this frame's.
					const float f = std::clamp(simFrame.firstStep + step * simFrame.stepFraction, 0.0f, 1.0f);
					CardsToStrands::Affine stepParent = parent;
					// How far off this frame's way it was where the step begins, which may be before the frame does; the
					// colliders were as far off theirs.
					CardsToStrands::Vec3 late;
					if (havePrevious) {
						stepParent = CardsToStrands::Blend(before, parent, chain.joints[0], f);
						if (sim.Started())
							late = sim.Joints()[0] - CardsToStrands::Vec3::Lerp(before.Apply(chain.joints[0]), parent.Apply(chain.joints[0]), f - simFrame.stepFraction);
					}
					const auto collidersAfter = collidersAt(f);
					auto collidersBefore = collidersAt(f - simFrame.stepFraction);
					for (auto& collider : collidersBefore) {
						collider.a += late;
						collider.b += late;
					}
					sim.Step(chain, stepParent, CardsToStrands::SimClock::kStepTime, chainSettings, collidersAfter.data(), collidersAfter.size(), collidersBefore.data(), { chainWind.x, chainWind.y, chainWind.z }, simFrame.time, simFrame.skipped);
				}
			} else {
				sim.Reset(chain, parent);
			}
			sim.Bones(chain, parent, simulate ? simFrame.displayAlpha : 1.0f, jointBones);
			for (const auto& bone : jointBones)
				toRows(bone, next++);
		}
		if (simulate)
			chainsThisFrame += static_cast<uint32_t>(asset.chains.size());
		return total;
	}

	bool StrandRenderer::QueueSimulation(Instance& a_instance, const std::vector<float4>& a_palette, const float3& a_eye, const float3& a_previousEye, SkinCB& o_cb)
	{
		const auto& asset = *a_instance.asset;
		const auto& style = a_instance.style;
		// Short hair (area seeding) barely moves: it keeps plain skinning. The first two points of a
		// strand are pinned, so it needs a third to move.
		if (!style.simulate || !asset.guideRest || asset.pointsPerStrand < 3 || asset.seedingUsed == SeedMode::Area || a_instance.simWeight <= 0.0f)
			return false;

		const uint32_t guidePoints = asset.guideCount * asset.guidePointCount;
		if (!a_instance.guideState || a_instance.guideCapacity != guidePoints) {
			a_instance.guideState.reset();
			a_instance.guideJoints.reset();
			a_instance.guideCapacity = 0;
			a_instance.lastSimFrame = UINT32_MAX;
			try {
				a_instance.guideState = std::make_unique<Buffer>(StructuredDesc(sizeof(GuidePoint), guidePoints, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0), nullptr, "HairStrands::GuideState");
				a_instance.guideState->CreateSRV(BufferSRVDesc(guidePoints));
				a_instance.guideState->CreateUAV(BufferUAVDesc(guidePoints));
				a_instance.guideJoints = std::make_unique<Buffer>(StructuredDesc(sizeof(GuideJoint), guidePoints, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0), nullptr, "HairStrands::GuideJoints");
				a_instance.guideJoints->CreateSRV(BufferSRVDesc(guidePoints));
				a_instance.guideJoints->CreateUAV(BufferUAVDesc(guidePoints));
				a_instance.guideCapacity = guidePoints;
			} catch (const std::exception& e) {
				a_instance.guideState.reset();
				logger::error("[HairStrands] Could not create the guide strand buffer: {}", e.what());
				return false;
			}
		}

		const bool haveHead = asset.headBone >= 0 && static_cast<uint32_t>(asset.headBone) < o_cb.boneCount;
		const uint32_t frameBone = haveHead ? static_cast<uint32_t>(asset.headBone) : 0;
		const bool reset = a_instance.lastSimFrame == UINT32_MAX || a_instance.simAssetSerial != asset.serial || RenderFrame() - a_instance.lastSimFrame > kMaxSimGapFrames;

		o_cb.headBone = frameBone;
		const bool headField = settings.collision && haveHead && a_instance.headField;
		o_cb.flags = SkinCB::kFollow | (reset ? SkinCB::kReset : 0u) | (settings.collision ? SkinCB::kCollide : 0u) | (headField ? SkinCB::kHeadField : 0u) | (a_instance.physicsHair ? SkinCB::kKeptOut : 0u);
		o_cb.headFieldCentre = asset.headCentre;
		o_cb.simWeight = a_instance.simWeight;

		// This frame's steps on the shared clock.
		o_cb.eyeShift = reset ? float3() : a_instance.simEye - a_eye;
		o_cb.previousToCurrent = a_previousEye - a_eye;
		o_cb.steps = simFrame.steps;
		o_cb.stepIndex = simFrame.index;
		o_cb.firstStep = simFrame.firstStep;
		o_cb.stepFraction = simFrame.stepFraction;
		o_cb.displayAlpha = simFrame.displayAlpha;
		o_cb.stepTime = CardsToStrands::SimClock::kStepTime;
		o_cb.teleportDistance = std::max(kTeleportDistance, kTeleportSpeed * simFrame.deltaTime);

		o_cb.gravity = CardsToStrands::StrandMotion::kGravity * style.gravity;
		o_cb.stiffness = style.stiffness;
		o_cb.holdScale = style.hold;
		o_cb.damping = style.damping;
		o_cb.airDrag = style.airDrag;
		o_cb.cohesion = style.cohesion;
		o_cb.friction = style.friction;
		o_cb.inertia = style.inertia;
		o_cb.wind = wind * style.windResponse;
		o_cb.windTime = simFrame.time;
		// The head's turn, in this frame's camera space.
		const auto headPose = [&](const std::vector<float4>& a_rows) {
			CardsToStrands::Affine pose;
			const float eyeRows[3] = { a_eye.x, a_eye.y, a_eye.z };
			for (int r = 0; r < 3; ++r)
				pose.rows[r] = { a_rows[frameBone * 3 + r].x, a_rows[frameBone * 3 + r].y, a_rows[frameBone * 3 + r].z, a_rows[frameBone * 3 + r].w - eyeRows[r] };
			return pose;
		};
		const bool havePrevious = a_instance.previousAbsolute.size() == a_palette.size() && a_instance.previousFrame + 1 == RenderFrame();
		const auto before = headPose(havePrevious ? a_instance.previousAbsolute : a_palette), after = headPose(a_palette);
		const CardsToStrands::Vec3 skull(asset.headCentre.x, asset.headCentre.y, asset.headCentre.z);
		const auto turn = CardsToStrands::MeasureTurn(before, after, skull, simFrame, style.inertia);
		// Put elsewhere, the hair starts over there. The shader sees a root that jumped, but not where the head
		// turned as well: the turn takes the hair along.
		if (haveHead && (after.Apply(skull) - before.Apply(skull)).Length() > o_cb.teleportDistance)
			o_cb.flags |= SkinCB::kReset;
		if (o_cb.flags & SkinCB::kReset)
			a_instance.stirred = 0.0f;
		else if (haveHead && simFrame.deltaTime > 0.0f) {
			float moved = 0.0f;
			for (int k = 0; k < 4; ++k) {
				const CardsToStrands::Vec3 at = skull + CardsToStrands::Vec3(k == 1 ? kStirRadius : 0.0f, k == 2 ? kStirRadius : 0.0f, k == 3 ? kStirRadius : 0.0f);
				moved = std::max(moved, (after.Apply(at) - before.Apply(at)).Length());
			}
			const float share = std::clamp((moved * (1.0f - simFrame.skipped) / simFrame.deltaTime - kStirFrom) / (kStirFull - kStirFrom), 0.0f, 1.0f);
			const float rate = share > a_instance.stirred ? kStirRate : kStirSettleRate;
			a_instance.stirred += (share - a_instance.stirred) * (1.0f - std::exp(-rate * simFrame.deltaTime));
		}
		o_cb.stirred = a_instance.stirred;
		o_cb.carriedTurn = { turn.carried[0], turn.carried[1], turn.carried[2], turn.carried[3] };
		o_cb.excessTurn = { turn.excess[0], turn.excess[1], turn.excess[2], turn.excess[3] };
		o_cb.excessFrom = { turn.excessFrom.x, turn.excessFrom.y, turn.excessFrom.z };
		o_cb.excessTo = { turn.excessTo.x, turn.excessTo.y, turn.excessTo.z };

		// The body: its distance field where the actor has a collision mesh (RunSimulations), else the
		// bone capsules (always, with simple physics). The head sphere, without a head field, is the
		// first of them and stays.
		const bool bodyMesh = settings.collision && !settings.simpleCollision && haveHead && bodyCollision->HasMesh(a_instance.actorId) && GetBodyPrograms().Ready();
		if (settings.collision) {
			o_cb.colliderCount = bodyMesh ? std::min(a_instance.colliderCount, a_instance.headField ? 0u : 1u) : a_instance.colliderCount;
			for (uint32_t k = 0; k < a_instance.colliderCount * 2; ++k) {
				const float4 eye(a_eye.x, a_eye.y, a_eye.z, 0.0f);
				o_cb.colliders[k] = a_instance.colliders[k] - eye;
				const float4 previous = a_instance.previousColliders[k] - eye;
				const CardsToStrands::Vec3 start = turn.ApplyExcess({ previous.x, previous.y, previous.z });
				o_cb.previousColliders[k] = { start.x, start.y, start.z, previous.w };
			}
		}
		Instance::Queued queued;
		if (haveHead) {
			const float4* rows = &a_palette[frameBone * 3];
			const float scale = float3(rows[0].x, rows[1].x, rows[2].x).Length();
			const float4 centre(asset.headCentre.x, asset.headCentre.y, asset.headCentre.z, 1.0f);
			const float3 reachCentre = float3(rows[0].Dot(centre), rows[1].Dot(centre), rows[2].Dot(centre)) - a_eye;
			const float reach = (asset.reach * kReachStretch + kReachMargin) * scale;
			if (settings.collision && settings.cardCollision && asset.cardCollision) {
				auto& cards = queued.cards;
				cards.mesh = asset.cardCollision.get();
				cards.palette = &a_instance.paletteData;
				cards.bones = o_cb.boneCount;
				cards.headBone = frameBone;
				cards.previousToCurrent = a_previousEye - a_eye;
				for (const auto& sim : a_instance.chainSims)
					cards.chainJoints.push_back(&sim.Joints());
				cards.reachCentre = reachCentre;
				cards.reach = reach;
			}
			if (bodyMesh) {
				queued.wantsBody = true;
				bodyCollision->Request(a_instance.actorId, a_eye, reachCentre, reach, a_instance.distance, a_instance.isPlayer);
				o_cb.bodyMinClearance = (asset.carried ? kBodyCardMinClearance : kBodyMinClearance) * scale;
				o_cb.bodyMaxClearance = (asset.carried ? kBodyCardClearance : kBodyMaxClearance) * scale;
			}
		}

		queued.asset = a_instance.asset;
		queued.constants = o_cb;
		queued.eye = a_eye;
		queued.frame = RenderFrame();
		a_instance.queued = std::move(queued);
		// Nothing to follow before the first simulation is done: this frame's draw is as the game would have it.
		o_cb.flags &= ~SkinCB::kReset;
		if (reset) {
			o_cb.flags = 0;
			o_cb.simWeight = 0.0f;
		}
		return true;
	}

	void StrandRenderer::BuildHeadField(Instance& a_instance, RE::BSGeometry* a_geometry, RE::NiSkinInstance* a_skin)
	{
		// The head sphere is fitted inside the hair, so it lies well inside the forehead, face
		// and back of the head: hair pressed that way went into the head before it stopped. The
		// head mesh itself is stored as a radial height field around the hair's skull centre:
		// per direction, the distance to the outermost head surface.
		const auto& asset = *a_instance.asset;
		a_instance.headFieldSerial = asset.serial;
		a_instance.headField.reset();
		const auto log = [&](std::string_view a_text) {
			if (a_instance.isPlayer)
				logger::info("[HairStrands] {}: {}", a_instance.key.ToString(), a_text);
			else
				logger::debug("[HairStrands] {}: {}", a_instance.key.ToString(), a_text);
		};
		auto* userData = a_geometry->GetUserData();
		auto* actor = userData ? userData->As<RE::Actor>() : nullptr;
		if (!actor || asset.headBone < 0 || static_cast<uint32_t>(asset.headBone) >= a_skin->skinData->GetBoneCount())
			return;
		auto* face = FindFaceGeometry(actor);
		auto* faceSkin = face ? face->GetGeometryRuntimeData().skinInstance.get() : nullptr;
		if (!faceSkin || !faceSkin->skinData) {
			log("no skinned head mesh; collision uses the head sphere");
			return;
		}
		HairMeshData mesh;
		std::string error;
		if (!ExtractHairMesh(face, mesh, error)) {
			log(std::format("head mesh {} unreadable ({}); collision uses the head sphere", face->name.c_str(), error));
			return;
		}
		const int32_t faceHead = FindBone(mesh.boneNames, "npc head");
		if (faceHead < 0) {
			log(std::format("head mesh {} is not skinned to the head bone; collision uses the head sphere", face->name.c_str()));
			return;
		}

		// Head mesh skin space -> head bone -> the hair's skin space. Bind poses only: the field
		// rides the head bone, whatever pose either mesh is drawn in.
		const RE::NiTransform toHair = a_skin->skinData->GetBoneDataSkinToBone(asset.headBone).Invert() * faceSkin->skinData->GetBoneDataSkinToBone(faceHead);
		std::vector<float3> points(mesh.positions.size());
		std::vector<uint8_t> onHead(mesh.positions.size(), 0);
		for (size_t v = 0; v < points.size(); ++v) {
			float headWeight = 0.0f;
			for (int i = 0; i < 4; ++i)
				headWeight += mesh.boneIndices[v][i] == faceHead ? mesh.boneWeights[v][i] : 0.0f;
			const auto& position = mesh.positions[v];
			const RE::NiPoint3 p = toHair * RE::NiPoint3(position.x, position.y, position.z);
			points[v] = float3(p.x, p.y, p.z) - asset.headCentre;
			onHead[v] = headWeight >= kHeadFieldMinHeadWeight;
		}

		// Splat points over every head triangle; each texel keeps the outermost.
		constexpr uint32_t size = kHeadFieldSize;
		std::vector<float> field(size * size, 0.0f);
		const auto splat = [&](const float3& a_point) {
			const float radius = a_point.Length();
			if (!(radius > 1e-3f) || radius > kHeadFieldMaxRadius)
				return;
			const float2 uv = OctahedralUV(a_point / radius);
			const uint32_t x = std::min(static_cast<uint32_t>(std::max(uv.x, 0.0f) * size), size - 1);
			const uint32_t y = std::min(static_cast<uint32_t>(std::max(uv.y, 0.0f) * size), size - 1);
			field[y * size + x] = std::max(field[y * size + x], radius);
		};
		for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
			const uint32_t i0 = mesh.indices[t], i1 = mesh.indices[t + 1], i2 = mesh.indices[t + 2];
			if (i0 >= points.size() || i1 >= points.size() || i2 >= points.size() || !onHead[i0] || !onHead[i1] || !onHead[i2])
				continue;
			const float3 a = points[i0], ab = points[i1] - a, ac = points[i2] - a;
			const float longest = std::max({ ab.Length(), ac.Length(), (ac - ab).Length() });
			if (!std::isfinite(longest) || longest > kHeadFieldMaxRadius)
				continue;
			const uint32_t steps = std::clamp(static_cast<uint32_t>(std::ceil(longest / kHeadFieldSampleSpacing)), 1u, 64u);
			for (uint32_t i = 0; i <= steps; ++i) {
				for (uint32_t j = 0; i + j <= steps; ++j)
					splat(a + ab * (static_cast<float>(i) / steps) + ac * (static_cast<float>(j) / steps));
			}
		}

		// Close small holes (eye sockets, the mouth) from their surroundings. A texel needs at
		// least four filled neighbours, so the straight edge of the neck opening does not grow.
		for (uint32_t pass = 0; pass < kHeadFieldFillPasses; ++pass) {
			std::vector<float> filled = field;
			for (uint32_t y = 0; y < size; ++y) {
				for (uint32_t x = 0; x < size; ++x) {
					if (field[y * size + x] > 0.0f)
						continue;
					float sum = 0.0f;
					uint32_t count = 0;
					for (uint32_t ny = y ? y - 1 : 0; ny <= std::min(y + 1, size - 1); ++ny) {
						for (uint32_t nx = x ? x - 1 : 0; nx <= std::min(x + 1, size - 1); ++nx) {
							if (field[ny * size + nx] > 0.0f) {
								sum += field[ny * size + nx];
								++count;
							}
						}
					}
					if (count >= 4)
						filled[y * size + x] = sum / count;
				}
			}
			field.swap(filled);
		}

		std::vector<float> radii;
		std::ranges::copy_if(field, std::back_inserter(radii), [](float a_radius) { return a_radius > 0.0f; });
		const float coverage = static_cast<float>(radii.size()) / field.size();
		if (coverage < kHeadFieldMinCoverage) {
			log(std::format("head mesh {} covers only {:.0f}% of directions; collision uses the head sphere", face->name.c_str(), coverage * 100.0f));
			return;
		}
		// A head round the hair's skull centre has a median radius near the sphere fitted inside
		// the hair. Anything else means the two meshes do not share that centre.
		std::ranges::nth_element(radii, radii.begin() + radii.size() / 2);
		const float median = radii[radii.size() / 2];
		if (!(median > asset.headRadius * kHeadFieldMinMedianRatio && median < asset.headRadius * kHeadFieldMaxMedianRatio)) {
			log(std::format("head mesh {} does not sit round the hair's skull centre (median radius {:.1f}, head sphere {:.1f}); collision uses the head sphere", face->name.c_str(), median, asset.headRadius));
			return;
		}
		// Long ears, muzzles and horns: hair passing into their directions would be thrown out
		// to their tips.
		for (auto& radius : field)
			radius = std::min(radius, median * kHeadFieldMaxRadiusRatio);
		D3D11_SUBRESOURCE_DATA init{ field.data(), 0, 0 };
		try {
			a_instance.headField = std::make_unique<Buffer>(StructuredDesc(sizeof(float), size * size, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0), &init, "HairStrands::HeadField");
			a_instance.headField->CreateSRV(BufferSRVDesc(size * size));
		} catch (const std::exception& e) {
			a_instance.headField.reset();
			logger::error("[HairStrands] Could not create the head field: {}", e.what());
			return;
		}
		log(std::format("head collider from head mesh {} ({:.0f}% of directions)", face->name.c_str(), coverage * 100.0f));
	}

	void StrandRenderer::GatherColliders(Instance& a_instance, RE::NiSkinInstance* a_skin, const std::vector<float4>& a_palette, uint32_t a_bones) const
	{
		const auto before = a_instance.colliders;
		const uint32_t lastCount = a_instance.colliderCount;
		uint32_t count = 0;
		const auto add = [&](const float3& a_a, const float3& a_b, float a_radius) {
			if (count >= kMaxColliders || !(a_radius > 0.0f))
				return;
			a_instance.colliders[count * 2] = { a_a.x, a_a.y, a_a.z, a_radius };
			a_instance.colliders[count * 2 + 1] = { a_b.x, a_b.y, a_b.z, 0.0f };
			++count;
		};

		// The head: without the head field, a sphere round the skull centre, fitted just inside
		// the strands when they were generated.
		const auto& asset = *a_instance.asset;
		const bool haveHead = asset.headBone >= 0 && static_cast<uint32_t>(asset.headBone) < a_bones;
		if (!a_instance.headField) {
			const float4* rows = &a_palette[(haveHead ? static_cast<size_t>(asset.headBone) : 0) * 3];
			const float4 centre(asset.headCentre.x, asset.headCentre.y, asset.headCentre.z, 1.0f);
			const float3 headCentre(rows[0].Dot(centre), rows[1].Dot(centre), rows[2].Dot(centre));
			add(headCentre, headCentre, asset.headRadius * float3(rows[0].x, rows[1].x, rows[2].x).Length());
		}

		// The body, from the head bone down its humanoid skeleton. The radii are well inside a body,
		// and a point is never pushed further out than its own target lies.
		const bool capsules = settings.simpleCollision || !asset.chains.empty() || !bodyCollision->HasField(a_instance.actorId);
		const BodySkeleton skeleton = FindBodySkeleton(capsules && haveHead && a_skin->bones ? a_skin->bones[asset.headBone] : nullptr);
		if (skeleton.Has(BodySlot::Neck)) {
			const float scale = skeleton.end[static_cast<uint32_t>(BodySlot::Neck)]->world.scale;  // the head's
			const auto capsule = [&](BodySlot a_slot, float a_radius) {
				const auto slot = static_cast<uint32_t>(a_slot);
				if (skeleton.Has(a_slot))
					add(ToFloat3(skeleton.start[slot]->world.translate), ToFloat3(skeleton.end[slot]->world.translate), a_radius * scale);
			};
			capsule(BodySlot::Neck, kNeckRadius);
			capsule(BodySlot::Chest, kChestRadius);
			capsule(BodySlot::Back, kBackRadius);
			capsule(BodySlot::LeftShoulder, kShoulderRadius);
			capsule(BodySlot::LeftArm, kArmRadius);
			capsule(BodySlot::RightShoulder, kShoulderRadius);
			capsule(BodySlot::RightArm, kArmRadius);
		}
		a_instance.colliderCount = count;
		a_instance.previousColliders = lastCount == count && a_instance.colliderFrame + 1 == RenderFrame() ? before : a_instance.colliders;
		a_instance.colliderFrame = RenderFrame();
	}

	void StrandRenderer::UpdateBody(Instance& a_instance, RE::BSGeometry* a_geometry, RE::NiSkinInstance* a_skin)
	{
		const auto& asset = *a_instance.asset;
		auto* userData = a_geometry->GetUserData();
		auto* actor = userData ? userData->As<RE::Actor>() : nullptr;
		if (!actor || asset.headBone < 0 || static_cast<uint32_t>(asset.headBone) >= a_skin->skinData->GetBoneCount() || !a_skin->bones)
			return;
		auto* head = a_skin->bones[asset.headBone];
		if (head)
			bodyCollision->Update(actor, head, bodyCollision->Reads(actor->GetFormID()) ? FindFaceGeometry(actor) : nullptr, a_instance.isPlayer);
	}

	ID3D11RasterizerState* StrandRenderer::GetNoCullState(ID3D11RasterizerState* a_current)
	{
		auto& slot = noCullStates[a_current];
		if (slot)
			return slot.get();
		D3D11_RASTERIZER_DESC desc{};
		if (a_current) {
			a_current->GetDesc(&desc);
		} else {
			desc.FillMode = D3D11_FILL_SOLID;
			desc.DepthClipEnable = TRUE;
		}
		// Ribbons face the camera, but their winding depends on the strand's direction.
		desc.CullMode = D3D11_CULL_NONE;
		if (FAILED(globals::d3d::device->CreateRasterizerState(&desc, slot.put())))
			return a_current;
		Util::SetResourceName(slot.get(), "HairStrands::NoCullRasterizer");
		return slot.get();
	}

	// Depth states are built in the game's own (standard) depth convention, as it requests them:
	// ReverseZ's OMSetDepthStencilState hook flips whatever is bound when the depth target and
	// projection are reversed, exactly as it does for the game's draws.
	ID3D11DepthStencilState* StrandRenderer::GetStrandDepthState(ID3D11DepthStencilState* a_current)
	{
		auto& slot = strandDepthStates[a_current];
		if (slot)
			return slot.get();
		D3D11_DEPTH_STENCIL_DESC desc{};
		if (a_current) {
			a_current->GetDesc(&desc);
		} else {
			desc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
			desc.StencilReadMask = D3D11_DEFAULT_STENCIL_READ_MASK;
			desc.StencilWriteMask = D3D11_DEFAULT_STENCIL_WRITE_MASK;
			desc.FrontFace = desc.BackFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS };
		}
		// Alpha-tested hair is shaded with an equal test against its depth prepass, which no
		// strand off the card surface can pass. Strands are opaque: test and write like any.
		desc.DepthEnable = TRUE;
		desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		if (desc.DepthFunc == D3D11_COMPARISON_EQUAL)
			desc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
		if (FAILED(globals::d3d::device->CreateDepthStencilState(&desc, slot.put())))
			return a_current;
		Util::SetResourceName(slot.get(), "HairStrands::DepthState");
		return slot.get();
	}

	ID3D11DepthStencilState* StrandRenderer::GetCardDepthState(ID3D11DepthStencilState* a_current, bool a_known)
	{
		auto& slot = cardDepthStates[a_known][a_current];
		if (slot)
			return slot.get();
		D3D11_DEPTH_STENCIL_DESC desc{};
		if (!a_current)
			return a_current;
		a_current->GetDesc(&desc);
		// The cards were drawn in the prepass by the same vertex shader, so an equal test would pass, but for
		// passes with a depth bias; widened, they also show if that draw was missed. Writes stay as the pass
		// has them (off for blended hair), unless the depth is known to be drawn: a pass that writes depth and
		// may discard is tested after its pixel shader, which would light every layer of the hair.
		if (desc.DepthFunc == D3D11_COMPARISON_EQUAL) {
			desc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
			if (a_known)
				desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		}
		if (FAILED(globals::d3d::device->CreateDepthStencilState(&desc, slot.put())))
			return a_current;
		Util::SetResourceName(slot.get(), "HairStrands::CardDepthState");
		return slot.get();
	}

	void StrandRenderer::Draw(Instance& a_instance, ShaderVariant* a_variant, const D3D11_VIEWPORT* a_viewport, bool a_depthOnly)
	{
		auto* context = globals::d3d::context;
		auto& shadowState = globals::game::shadowState->GetRuntimeData();
		const auto& asset = *a_instance.asset;
		const auto& style = a_instance.style;

		if (a_depthOnly) {
			// Of the passes that hid the cards, only those writing depth need the strands' depth.
			winrt::com_ptr<ID3D11DepthStencilState> depthState;
			UINT ref = 0;
			context->OMGetDepthStencilState(depthState.put(), &ref);
			if (depthState) {
				D3D11_DEPTH_STENCIL_DESC desc{};
				depthState->GetDesc(&desc);
				if (!desc.DepthEnable || desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ZERO)
					return;
			}
			const uint32_t descriptor = globals::state->currentPixelDescriptor;
			if (loggedDepthPasses.insert(descriptor).second)
				logger::info("[HairStrands] Strand depth drawn in Utility pass {:#x}", descriptor);
		}

		StrandDrawCB cb{};
		cb.pointsPerStrand = asset.pointsPerStrand;
		cb.subdivisions = a_instance.subdivisions;
		cb.widthScale = a_instance.widthScale;
		cb.minWidthPerDistance = a_instance.minWidthPerDistance;
		cb.previousWidthScale = a_instance.previousWidthScale;
		cb.previousMinWidthPerDistance = a_instance.previousMinWidthPerDistance;
		cb.eyeDelta = a_instance.skinEye - ToFloat3(shadowState.posAdjust.getEye());
		cb.previousEyeDelta = a_instance.skinPreviousEye - ToFloat3(shadowState.previousPosAdjust.getEye());
		cb.rootWidth = style.rootWidth;
		cb.tipWidth = style.tipWidth;
		cb.waveAmplitude = style.waveAmplitude;
		cb.waveLength = style.waveLength;
		cb.curlRadius = style.curlRadius;
		cb.curlLength = style.curlLength;
		cb.curlStart = style.curlStart;
		cb.frizz = style.frizz;
		cb.flyaways = style.flyaways;
		// Hair of no chosen type curls where, and in the locks, its cards are painted.
		const bool asPainted = style.preset == HairPreset::Auto && asset.paintedCurl;
		cb.curlCoherence = asPainted ? kPaintedCurlCoherence : style.clumpStrength;
		cb.curlAsPainted = asPainted;
		cb.tucked = asset.grown ? std::min(kTucked + style.waveAmplitude + style.curlRadius, kMostTucked) : 0.0f;
		cb.forward = a_instance.blended;
		drawCB->Update(cb);

		// A hair kept wholly as cards, or whose strands only carry them (it has no variant): only its cards.
		if (asset.strandCount == 0 || a_instance.activeStrands == 0 || !a_instance.skinned || !a_variant) {
			DrawCards(a_instance, a_viewport, a_depthOnly);
			return;
		}

		globals::profiler->BeginPass(a_depthOnly ? "HairStrands::StrandsDepth" : "HairStrands::StrandsLighting");

		// Everything below is put back exactly, so the game's cached state stays true. All of it
		// goes through ReverseZ's context hooks: its read-backs return the depth, rasterizer and
		// viewport state as requested (unflipped) and its setters map what is bound, so reading,
		// setting and restoring through them keeps the bound state consistent with the game's.
		winrt::com_ptr<ID3D11VertexShader> oldVS;
		context->VSGetShader(oldVS.put(), nullptr, nullptr);
		winrt::com_ptr<ID3D11PixelShader> oldPS;
		context->PSGetShader(oldPS.put(), nullptr, nullptr);
		winrt::com_ptr<ID3D11InputLayout> oldLayout;
		context->IAGetInputLayout(oldLayout.put());
		D3D11_PRIMITIVE_TOPOLOGY oldTopology{};
		context->IAGetPrimitiveTopology(&oldTopology);
		ID3D11Buffer* oldCB = nullptr;
		context->VSGetConstantBuffers(7, 1, &oldCB);
		ID3D11ShaderResourceView* oldSRVs[3]{};
		context->VSGetShaderResources(0, 3, oldSRVs);
		// The lighting draw reads its colour from t0: the strands' gap-filled colour texture
		// in place of the card texture.
		ID3D11ShaderResourceView* colour = a_depthOnly ? nullptr : asset.colour.get();
		ID3D11ShaderResourceView* oldColour = nullptr;
		if (colour)
			context->PSGetShaderResources(0, 1, &oldColour);
		winrt::com_ptr<ID3D11RasterizerState> oldRS;
		context->RSGetState(oldRS.put());
		winrt::com_ptr<ID3D11DepthStencilState> oldDepthState;
		UINT stencilRef = 0;
		context->OMGetDepthStencilState(oldDepthState.put(), &stencilRef);

		ID3D11Buffer* drawBuffer = drawCB->CB();
		ID3D11ShaderResourceView* srvs[3] = { asset.restPoints->srv.get(), asset.strandInfo->srv.get(), a_instance.skinned->srv.get() };
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
		// The depth prepass needs only the strands' depth: the same vertex shader as their lighting
		// draw, so both passes produce the same depth, and no pixel shader.
		context->VSSetShader(a_variant->vs.get(), nullptr, 0);
		context->PSSetShader(a_depthOnly ? nullptr : a_variant->ps.get(), nullptr, 0);
		context->VSSetConstantBuffers(7, 1, &drawBuffer);
		context->VSSetShaderResources(0, 3, srvs);
		if (colour)
			context->PSSetShaderResources(0, 1, &colour);
		context->RSSetState(GetNoCullState(oldRS.get()));
		context->OMSetDepthStencilState(GetStrandDepthState(oldDepthState.get()), stencilRef);
		if (a_viewport)
			context->RSSetViewports(1, a_viewport);

		const uint32_t renderPoints = (asset.pointsPerStrand - 1) * a_instance.subdivisions + 1;
		context->DrawInstanced(renderPoints * 2, a_instance.activeStrands, 0, 0);

		context->OMSetDepthStencilState(oldDepthState.get(), stencilRef);
		context->RSSetState(oldRS.get());
		context->VSSetShaderResources(0, 3, oldSRVs);
		if (colour) {
			context->PSSetShaderResources(0, 1, &oldColour);
			if (oldColour)
				oldColour->Release();
		}
		context->VSSetConstantBuffers(7, 1, &oldCB);
		context->PSSetShader(oldPS.get(), nullptr, 0);
		context->VSSetShader(oldVS.get(), nullptr, 0);
		context->IASetPrimitiveTopology(oldTopology);
		context->IASetInputLayout(oldLayout.get());
		for (auto* srv : oldSRVs) {
			if (srv)
				srv->Release();
		}
		if (oldCB)
			oldCB->Release();

		globals::profiler->EndPass();

		DrawCards(a_instance, a_viewport, a_depthOnly);
	}

	void StrandRenderer::DrawCards(Instance& a_instance, const D3D11_VIEWPORT* a_viewport, bool a_depthOnly, Instance* a_shape, const HairOrnament* a_ornament, std::optional<uint32_t> a_descriptor)
	{
		Instance& drawn = a_shape ? *a_shape : a_instance;
		const auto& asset = *a_instance.asset;
		if (asset.cardIndexCount == 0 || !asset.cardVertices || !asset.cardIndices || !a_instance.movedCards || !cardCB)
			return;
		// The card shaders of the lighting permutation that drew the hair (requested in its lighting
		// pass); in the depth prepass, its vertex shader with the alpha-testing depth shader, or with
		// none when the pass does not alpha-test (depth alone, as the game writes it). Cards whose
		// depth the prepass drew must be shaded: while this permutation compiles, the lighting pass
		// uses the one that drew their depth.
		const bool locks = a_instance.locks && !a_ornament;
		ShaderVariant* variant = nullptr;
		uint32_t descriptor = a_descriptor.value_or(drawn.strandDescriptor);
		{
			std::scoped_lock lock(variantMutex);
			const auto& known = cardVariants[locks];
			auto it = known.find(descriptor);
			if ((it == known.end() || !it->second->Ready()) && !a_depthOnly && drawn.cardDepthFrame == RenderFrame()) {
				descriptor = drawn.cardDepthDescriptor;
				it = known.find(descriptor);
			}
			if (it != known.end() && it->second->Ready())
				variant = it->second.get();
		}
		if (!variant)
			return;
		ID3D11PixelShader* pixelShader = variant->ps.get();
		if (a_depthOnly) {
			const bool alphaTest = globals::state->currentPixelDescriptor & static_cast<uint32_t>(UtilityFlags::AlphaTest);
			pixelShader = alphaTest ? GetCardDepthShader(locks) : nullptr;
			if (alphaTest && !pixelShader)
				return;
		}
		auto* context = globals::d3d::context;
		auto& shadowState = globals::game::shadowState->GetRuntimeData();

		CardDrawCB cb{};
		cb.eyeDelta = a_instance.skinEye - ToFloat3(shadowState.posAdjust.getEye());
		cb.previousEyeDelta = a_instance.skinPreviousEye - ToFloat3(shadowState.previousPosAdjust.getEye());
		cb.texcoordOffset = drawn.texcoordOffset;
		cb.leastHalfWidth = 0.5f * a_instance.leastStrandWidth;
		cb.halfWidth = 0.5f * asset.cardStrandWidth * a_instance.cardStrandWidth;
		cb.spread = a_instance.style.spread;
		cb.flyaways = a_instance.style.flyaways;
		cb.gather = asset.grown ? (a_instance.fading ? 0.0f : a_instance.cardsGiveWay) : a_instance.cardStrands > 0 ? asset.cardsGiveWay :
		                                                                                                              0.0f;
		cb.grown = asset.grown > 0;
		cb.forward = a_instance.blended;
		const float strandPixels = asset.cardStrandWidth * a_instance.pixelsPerUnit;
		cb.styled = Smoothstep(kStyledStrandPixels.x, kStyledStrandPixels.y, strandPixels);

		globals::profiler->BeginPass(a_depthOnly ? "HairStrands::CardsDepth" : "HairStrands::CardsLighting");

		// As Draw: everything is put back exactly, read and set through ReverseZ's hooks. The cards
		// keep the pass's rasterizer state (culling as authored), blend state and textures.
		winrt::com_ptr<ID3D11VertexShader> oldVS;
		context->VSGetShader(oldVS.put(), nullptr, nullptr);
		winrt::com_ptr<ID3D11PixelShader> oldPS;
		context->PSGetShader(oldPS.put(), nullptr, nullptr);
		winrt::com_ptr<ID3D11InputLayout> oldLayout;
		context->IAGetInputLayout(oldLayout.put());
		D3D11_PRIMITIVE_TOPOLOGY oldTopology{};
		context->IAGetPrimitiveTopology(&oldTopology);
		winrt::com_ptr<ID3D11Buffer> oldIndexBuffer;
		DXGI_FORMAT oldIndexFormat{};
		UINT oldIndexOffset = 0;
		context->IAGetIndexBuffer(oldIndexBuffer.put(), &oldIndexFormat, &oldIndexOffset);
		ID3D11Buffer* oldCB = nullptr;
		context->VSGetConstantBuffers(7, 1, &oldCB);
		ID3D11ShaderResourceView* oldSRVs[3]{};
		context->VSGetShaderResources(0, 3, oldSRVs);
		winrt::com_ptr<ID3D11DepthStencilState> oldDepthState;
		UINT stencilRef = 0;
		context->OMGetDepthStencilState(oldDepthState.put(), &stencilRef);
		D3D11_VIEWPORT oldViewport{};
		UINT viewports = 1;
		context->RSGetViewports(&viewports, &oldViewport);

		ID3D11Buffer* drawBuffer = cardCB->CB();
		ID3D11ShaderResourceView* srvs[3] = { asset.cardVertices->srv.get(), a_instance.movedCards->srv.get(), locks && asset.strandNodes ? asset.strandNodes->srv.get() : nullptr };
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		context->IASetIndexBuffer(asset.cardIndices.get(), DXGI_FORMAT_R32_UINT, 0);
		context->VSSetShader(variant->vs.get(), nullptr, 0);
		context->PSSetShader(pixelShader, nullptr, 0);
		context->VSSetConstantBuffers(7, 1, &drawBuffer);
		context->VSSetShaderResources(0, 3, srvs);
		context->OMSetDepthStencilState(GetCardDepthState(oldDepthState.get(), !a_depthOnly && drawn.cardDepthFrame == RenderFrame()), stencilRef);
		if (a_viewport)
			context->RSSetViewports(1, a_viewport);

		const auto draw = [&](uint32_t a_count, uint32_t a_first) {
			cardCB->Update(cb);
			context->DrawIndexed(a_count, a_first, 0);
			cardTrianglesThisFrame += a_count / 3;
		};
		if (locks) {
			// The cards first, as strands may blend over them.
			draw(asset.locks.indexCount, asset.locks.firstIndex);
			if (a_instance.cardStrands > 0) {
				cb.strands = 1;
				draw(asset.strandIndexEnds[a_instance.cardStrands - 1] - asset.strandFirstIndex, asset.strandFirstIndex);
			}
		} else {
			draw(a_ornament ? a_ornament->indexCount : asset.cardIndexCount, a_ornament ? a_ornament->firstIndex : 0);
		}
		if (a_depthOnly) {
			drawn.cardDepthDescriptor = descriptor;
			drawn.cardDepthFrame = RenderFrame();
		}

		if (viewports > 0)
			context->RSSetViewports(1, &oldViewport);
		context->OMSetDepthStencilState(oldDepthState.get(), stencilRef);
		context->VSSetShaderResources(0, 3, oldSRVs);
		context->VSSetConstantBuffers(7, 1, &oldCB);
		context->PSSetShader(oldPS.get(), nullptr, 0);
		context->VSSetShader(oldVS.get(), nullptr, 0);
		context->IASetIndexBuffer(oldIndexBuffer.get(), oldIndexFormat, oldIndexOffset);
		context->IASetPrimitiveTopology(oldTopology);
		context->IASetInputLayout(oldLayout.get());
		for (auto* srv : oldSRVs) {
			if (srv)
				srv->Release();
		}
		if (oldCB)
			oldCB->Release();

		globals::profiler->EndPass();
	}

	void StrandRenderer::OnSetupGeometry(RE::BSRenderPass* a_pass)
	{
		RestoreHiddenViewport();

		// Main world view only: reflections and cubemaps keep the cards.
		auto* state = globals::state;
		if (!state->inWorld || (state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections)))
			return;
		auto* geometry = a_pass->geometry;
		if (!geometry || !geometry->GetUserData())
			return;
		auto* skin = geometry->GetGeometryRuntimeData().skinInstance.get();
		if (!skin || !skin->skinPartition || !skin->skinData)
			return;
		TakeNewLooks();
		// Pixel descriptors carry no Skinned bit (the skin instance above is the test). Model-space
		// normal permutations shade from a normal map the strands cannot follow: keep their cards.
		const uint32_t descriptor = state->modifiedPixelDescriptor;
		if (descriptor & static_cast<uint32_t>(LightingFlags::ModelSpaceNormals))
			return;

		Instance* instance = FindOrCreateInstance(a_pass, geometry);
		// A shape can be first seen while its actor changes hairstyle: put on again, one is there beside the one
		// it replaces for a moment and is taken for its layer. So what is not hair, or goes with hair that is
		// not there, is looked at again, ever more rarely.
		if (!instance->isHair && instance->lastSeenFrame != frame && !ornamentHosts.contains(geometry)) {
			if ((instance->layer || instance->hosted) && HasMainHair(*instance)) {
				instance->framesAlone = 0;
			} else if (const uint32_t looks = instance->looks; ++instance->framesAlone > kFramesAlone << std::min(looks, 5u)) {
				Classify(*instance, a_pass, geometry);
				instance->looks = looks + 1;
			}
		}
		instance->lastSeenFrame = frame;
		if (SetupOrnament(a_pass, *instance, geometry, false))
			return;
		if (instance->layer) {
			const auto [twinGeometry, twin] = FindStrandTwin(*instance);
			if (!twin)
				return;
			if (twin->asset && twin->asset->carried) {
				auto* twinSkin = LiveTwinSkin(geometry, twinGeometry, twin->skinInstance, twin->vertexCount);
				if (twinSkin)
					SetupCarried(a_pass, *twin, twinGeometry, twinSkin, false);
				return;
			}
			HideCards(a_pass);
			// An alpha-tested layer under blended hair (KS Hairdos' "Hl" parts) draws the strands
			// in its own deferred pass: see DrawsTwin.
			if (!DrawsTwin(*instance, *twin) || (a_pass->shaderProperty && a_pass->shaderProperty->alpha < 0.99f))
				return;
			auto* twinSkin = LiveTwinSkin(geometry, twinGeometry, twin->skinInstance, twin->vertexCount);
			auto* variant = GetVariant(descriptor);
			if (twin->asset && twin->asset->cardIndexCount > 0) {
				GetCardVariant(descriptor, false);
				twin->texcoordOffset = MaterialTexcoordOffset(a_pass);
			}
			if (!twinSkin || !variant || !EnsureSkinShader() || !PrepareStrands(*twin, twinGeometry, twinSkin))
				return;
			twin->strandDescriptor = descriptor;
			twin->layerDrawFrame = RenderFrame();
			currentInstance = twin;
			currentVariant = variant;
			return;
		}
		if (instance->hosted) {
			// The host draws the whole hair; a fading actor keeps its cards, as the host does.
			if (const auto* host = FindGroupHost(*instance); host && DrawsStrands(*host) && (host->asset->carried || !(a_pass->shaderProperty && a_pass->shaderProperty->alpha < 0.99f)))
				HideCards(a_pass);
			return;
		}
		if (!instance->isHair)
			return;
		if (auto* actor = geometry->GetUserData()->As<RE::Actor>()) {
			const auto owner = instance->isPlayer ? ActorGroup::Player : actor->IsPlayerTeammate() ? ActorGroup::Follower :
			                                                                                         ActorGroup::Other;
			if (std::exchange(instance->owner, owner) != owner)
				instance->styleGeneration = UINT32_MAX;
		}
		if (instance->styleGeneration == UINT32_MAX) {
			ResolveStyle(*instance);
			if (instance->converted) {
				auto asset = RequestAsset(*instance, a_pass, geometry);
				if (!instance->asset || instance->asset->state != Asset::State::Ready)
					instance->asset = asset;
				else if (asset != instance->asset)
					instance->nextAsset = asset;  // keep drawing the old strands meanwhile
				else
					instance->nextAsset.reset();
			} else {
				instance->asset.reset();
				instance->nextAsset.reset();
			}
		}
		if (!instance->converted)
			return;
		if (!instance->asset || instance->asset->state != Asset::State::Ready)
			return;
		// Hair without a style of its own waves and curls as its cards are painted.
		if (!instance->authored && !instance->edited && instance->paintedCurlFrom != instance->asset->serial) {
			instance->paintedCurlFrom = instance->asset->serial;
			if (const auto& curl = instance->asset->paintedCurl)
				for (auto* style : { &instance->style, &instance->chosen })
					ApplyPaintedCurl(*style, curl.amplitude, curl.length, curl.coiled, settings.scales);
		}
		if (instance->asset->carried) {
			// Nothing in it moves: as cards it is what the game draws.
			SettleLook(*instance);
			if (instance->asset->still && !instance->wantsLocks)
				return;
			SetupCarried(a_pass, *instance, geometry, skin, false);
			return;
		}
		// A fading actor keeps its cards: strands have no alpha to fade with.
		if (a_pass->shaderProperty && a_pass->shaderProperty->alpha < 0.99f)
			return;
		// Its alpha-tested layer drew the strands this frame. Of the cards only those it keeps are left, whose
		// soft edges and faintest hairs are in this pass alone.
		if (instance->layerDrawFrame == RenderFrame()) {
			HideCards(a_pass);
			if (instance->asset->cardIndexCount > 0 && GetCardVariant(descriptor, false)) {
				currentInstance = instance;
				currentCardsOnly = descriptor;
			}
			return;
		}

		auto* variant = GetVariant(descriptor);
		if (instance->asset->cardIndexCount > 0) {
			GetCardVariant(descriptor, false);
			instance->texcoordOffset = MaterialTexcoordOffset(a_pass);
		}
		if (variant) {
			instance->strandDescriptor = descriptor;
		} else if (instance->lastPrepassFrame == RenderFrame()) {
			// The depth prepass already drew the strands in place of the cards, so the cards
			// cannot come back this frame: while this permutation compiles, shade with the one
			// that drew the prepass.
			variant = FindVariant(instance->strandDescriptor);
		}
		if (!variant || !EnsureSkinShader() || !PrepareStrands(*instance, geometry, skin))
			return;

		currentInstance = instance;
		currentVariant = variant;
		HideCards(a_pass);
	}

	bool StrandRenderer::SetupOrnament(RE::BSRenderPass* a_pass, Instance& a_shape, RE::BSGeometry* a_geometry, bool a_depthOnly)
	{
		const auto it = ornamentHosts.find(a_geometry);
		if (it == ornamentHosts.end() || it->second.skinInstance != a_shape.skinInstance || it->second.vertexCount != a_shape.vertexCount)
			return false;
		const auto host = instances.find(it->second.hair);
		if (host == instances.end())
			return false;
		auto& hair = *host->second;
		if (!hair.isHair || !hair.converted || !hair.asset || hair.asset->state != Asset::State::Ready || !hair.asset->carried || (hair.asset->still && !hair.wantsLocks))
			return false;
		const auto ornament = std::ranges::find(hair.asset->ornaments, it->second.id, &HairOrnament::id);
		if (ornament == hair.asset->ornaments.end())
			return false;
		auto* skin = LiveTwinSkin(a_geometry, it->second.hair, hair.skinInstance, hair.vertexCount);
		return skin && SetupCarried(a_pass, hair, it->second.hair, skin, a_depthOnly, &a_shape, &*ornament);
	}

	bool StrandRenderer::SetupCarried(RE::BSRenderPass* a_pass, Instance& a_hair, RE::BSGeometry* a_geometry, RE::NiSkinInstance* a_skin, bool a_depthOnly, Instance* a_shape, const HairOrnament* a_ornament)
	{
		// The passes drawn are an ornament's own, whatever its hair's are.
		Instance& drawn = a_shape ? *a_shape : a_hair;
		SettleLook(a_hair);
		const bool locks = a_hair.locks && !a_ornament;
		if (a_depthOnly) {
			// Only once a lighting pass can shade what this pass lays down.
			if (!HasCardVariant(drawn.strandDescriptor, locks))
				return false;
		} else {
			const uint32_t descriptor = globals::state->modifiedPixelDescriptor;
			const bool compiled = GetCardVariant(descriptor, locks) != nullptr;
			// Chosen but not yet compiled: it is asked for, and the cards serve meanwhile.
			if (a_hair.wantsLocks && !a_ornament && !locks) {
				GetCardVariant(descriptor, true);
				GetCardDepthShader(true);
			}
			// While this permutation compiles, cards the depth prepass moved are shaded with the one
			// that drew their depth: the game's own would fail the pass's equal test.
			if (!compiled && !(drawn.cardDepthFrame == RenderFrame() && !drawn.blended))
				return false;
			drawn.texcoordOffset = MaterialTexcoordOffset(a_pass);
			if (compiled)
				drawn.strandDescriptor = descriptor;
		}
		ShaderVariant* strands = nullptr;
		if (a_hair.asset->grown && a_hair.wantsLocks && !a_ornament) {
			a_hair.fading = a_pass->shaderProperty && a_pass->shaderProperty->alpha < 0.99f;
			// Once a frame, in the pass that has depth and deferred lighting if one does: DrawsTwin.
			const auto pass = instances.find(a_pass->geometry);
			const bool layer = pass != instances.end() && pass->second->layer;
			if (!a_hair.fading && (layer ? DrawsTwin(*pass->second, a_hair) : a_hair.layerDrawFrame != RenderFrame())) {
				if (!a_depthOnly) {
					const uint32_t descriptor = globals::state->modifiedPixelDescriptor;
					if (GetVariant(descriptor) || !FindVariant(a_hair.grownDescriptor))
						a_hair.grownDescriptor = descriptor;
					if (layer)
						a_hair.layerDrawFrame = RenderFrame();
				}
				// All of a frame's passes draw them or none does: SettleLook.
				strands = a_hair.grownReady && EnsureSkinShader() ? FindVariant(a_hair.grownDescriptor) : nullptr;
			}
		}
		if (!PrepareStrands(a_hair, a_geometry, a_skin))
			return false;
		if (a_depthOnly)
			drawn.lastPrepassFrame = RenderFrame();
		currentInstance = &a_hair;
		currentOrnament = a_ornament;
		currentShape = a_shape;
		currentVariant = strands;
		currentDepthOnly = a_depthOnly;
		if (a_shape)
			a_shape->ornamentFrame = RenderFrame();
		HideCards(a_pass);
		return true;
	}

	bool StrandRenderer::PrepareStrands(Instance& a_instance, RE::BSGeometry* a_geometry, RE::NiSkinInstance* a_skin)
	{
		// Once per rendered frame, in whichever of the hair's passes comes first.
		if (a_instance.lastSkinnedFrame != RenderFrame()) {
			a_instance.lastSkinnedFrame = RenderFrame();
			SettleLook(a_instance);
			a_instance.drawThisFrame = EnsureInstanceBuffers(a_instance) && UpdateLod(a_instance, a_geometry);
			// Only hair drawn and simulated reads its actor's head mesh and worn meshes.
			const auto& asset = *a_instance.asset;
			if (a_instance.drawThisFrame && a_instance.simWeight > 0.0f && settings.collision && a_instance.style.simulate && asset.seedingUsed != SeedMode::Area && asset.guideCount > 0) {
				if (a_instance.headFieldSerial != asset.serial)
					BuildHeadField(a_instance, a_geometry, a_skin);
				// Simple physics builds no collision mesh; one built before is evicted unseen.
				if (!settings.simpleCollision)
					UpdateBody(a_instance, a_geometry, a_skin);
			}
			a_instance.drawThisFrame = a_instance.drawThisFrame && Skin(a_instance, a_skin);
			if (a_instance.drawThisFrame) {
				strandsThisFrame += a_instance.activeStrands;
				++drawnThisFrame;
			}
		}
		return a_instance.drawThisFrame;
	}

	void StrandRenderer::RestoreHiddenViewport()
	{
		currentPass = nullptr;
		currentInstance = nullptr;
		currentOrnament = nullptr;
		currentCardsOnly.reset();
		currentShape = nullptr;
		currentVariant = nullptr;
		currentDepthOnly = false;
		if (cardsHidden) {
			// The last hidden pass never reached RestoreGeometry: never leave the viewport hidden.
			auto& shadowState = globals::game::shadowState->GetRuntimeData();
			shadowState.viewPort = savedViewport;
			shadowState.stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_VIEWPORT);
			cardsHidden = false;
		}
	}

	void StrandRenderer::OnUtilitySetupGeometry(RE::BSRenderPass* a_pass)
	{
		RestoreHiddenViewport();

		// Shadow maps keep the cards: strands cast no shadows of their own.
		auto* state = globals::state;
		if ((state->currentPixelDescriptor & static_cast<uint32_t>(UtilityFlags::RenderShadowmap)) ||
			(state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections)))
			return;
		auto* geometry = a_pass->geometry;
		if (!geometry)
			return;
		auto it = instances.find(geometry);
		auto* skin = geometry->GetGeometryRuntimeData().skinInstance.get();
		if (it == instances.end() || !skin || !skin->skinPartition || !skin->skinData || it->second->skinInstance != skin || it->second->vertexCount != skin->skinPartition->vertexCount)
			return;
		TakeNewLooks();
		Instance& instance = *it->second;

		if (SetupOrnament(a_pass, instance, geometry, true))
			return;
		if (instance.layer) {
			const auto [twinGeometry, twin] = FindStrandTwin(instance);
			if (!twin)
				return;
			if (twin->asset && twin->asset->carried) {
				auto* twinSkin = LiveTwinSkin(geometry, twinGeometry, twin->skinInstance, twin->vertexCount);
				if (twinSkin)
					SetupCarried(a_pass, *twin, twinGeometry, twinSkin, true);
				return;
			}
			HideCards(a_pass);
			// The blended hair over an alpha-tested layer has no depth prepass of its own: the
			// strands' depth goes in the layer's (see DrawsTwin).
			if (!DrawsTwin(instance, *twin) || (a_pass->shaderProperty && a_pass->shaderProperty->alpha < 0.99f))
				return;
			auto* twinSkin = LiveTwinSkin(geometry, twinGeometry, twin->skinInstance, twin->vertexCount);
			auto* variant = FindVariant(twin->strandDescriptor);
			if (!twinSkin || !variant || !EnsureSkinShader() || !PrepareStrands(*twin, twinGeometry, twinSkin))
				return;
			twin->lastPrepassFrame = RenderFrame();
			currentInstance = twin;
			currentVariant = variant;
			currentDepthOnly = true;
			return;
		}

		if (instance.hosted) {
			if (const auto* host = FindGroupHost(instance); host && DrawsStrands(*host) && (host->asset->carried || !(a_pass->shaderProperty && a_pass->shaderProperty->alpha < 0.99f)))
				HideCards(a_pass);
			return;
		}

		// The depth prepass takes the strands' depth in place of the cards'. The shadow mask and
		// every other screen-space pass built from this depth then see the strands, not whatever
		// lies behind them. The lighting pass that follows draws the same depth again. The
		// prepass (Main_RenderDepth) runs before the world pass, so inWorld is not set yet; the
		// instance itself, created by a world lighting pass, says this is the world's hair.
		if (!instance.isHair || !instance.converted || !instance.asset || instance.asset->state != Asset::State::Ready)
			return;
		if (instance.asset->carried) {
			SettleLook(instance);
			if (instance.asset->still && !instance.wantsLocks)
				return;
			SetupCarried(a_pass, instance, geometry, skin, true);
			return;
		}
		if (a_pass->shaderProperty && a_pass->shaderProperty->alpha < 0.99f)
			return;
		auto* variant = FindVariant(instance.strandDescriptor);
		if (!variant || !EnsureSkinShader() || !PrepareStrands(instance, geometry, skin))
			return;

		instance.lastPrepassFrame = RenderFrame();
		currentInstance = &instance;
		currentVariant = variant;
		currentDepthOnly = true;
		HideCards(a_pass);
	}

	void StrandRenderer::OnEffectSetupGeometry(RE::BSRenderPass* a_pass)
	{
		RestoreHiddenViewport();

		// An effect shader on the hair's shader property draws the cards' geometry again with
		// its own textures: a membrane from a magic effect, or an overlay such as dirt and blood.
		// The strands have no such pass, and the cards must not show: the effect is hidden with
		// them. Reflections keep the cards, and their effects.
		auto* state = globals::state;
		if (state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections))
			return;
		auto* geometry = a_pass->geometry;
		if (!geometry)
			return;
		auto it = instances.find(geometry);
		auto* skin = geometry->GetGeometryRuntimeData().skinInstance.get();
		if (it == instances.end() || !skin || !skin->skinPartition || it->second->skinInstance != skin || it->second->vertexCount != skin->skinPartition->vertexCount)
			return;
		const Instance& instance = *it->second;
		if (instance.ornamentFrame != UINT32_MAX && RenderFrame() - instance.ornamentFrame <= 1) {
			HideCards(a_pass);
			return;
		}
		if (instance.layer ? TwinDrawsStrands(instance) : instance.hosted ? HostDrawsStrands(instance) :
																			instance.isHair && DrawsStrands(instance))
			HideCards(a_pass);
	}

	void StrandRenderer::HideCards(RE::BSRenderPass* a_pass)
	{
		// The cards still draw (and still cast shadows elsewhere) but into a viewport past the
		// render target, so no fragment of them reaches the pixel shader.
		auto& shadowState = globals::game::shadowState->GetRuntimeData();
		savedViewport = shadowState.viewPort;
		shadowState.viewPort = { kHiddenViewportOrigin, kHiddenViewportOrigin, kHiddenViewportSize, kHiddenViewportSize, savedViewport.minDepth, savedViewport.maxDepth };
		shadowState.stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_VIEWPORT);
		currentPass = a_pass;
		cardsHidden = true;
	}

	bool StrandRenderer::GetCardViewport(D3D11_VIEWPORT& o_viewport)
	{
		// The viewport bound now is the hidden one as the game applied it. Any dynamic
		// resolution scale it applied shows in its size; apply the same to the saved one.
		D3D11_VIEWPORT applied{};
		UINT count = 1;
		// As requested: ReverseZ's read-back hook returns the unflipped depth range.
		globals::d3d::context->RSGetViewports(&count, &applied);
		const float scaleX = applied.Width / kHiddenViewportSize;
		const float scaleY = applied.Height / kHiddenViewportSize;
		if (count == 0 || applied.TopLeftX < kHiddenViewportOrigin * 0.1f || scaleX <= 0.0f || scaleY <= 0.0f) {
			// The hidden viewport never reached the draw: the cards were drawn, and the viewport
			// bound is already the right one for the strands.
			if (!loggedViewportMiss) {
				loggedViewportMiss = true;
				logger::warn("[HairStrands] Hiding the cards did not reach the draw; cards show under the strands");
			}
			return false;
		}
		// Depth range as requested: ReverseZ maps it again when Draw binds this viewport.
		o_viewport = { savedViewport.topLeftX * scaleX, savedViewport.topLeftY * scaleY, savedViewport.width * scaleX, savedViewport.height * scaleY, applied.MinDepth, applied.MaxDepth };
		return true;
	}

	void StrandRenderer::OnRestoreGeometry(RE::BSRenderPass* a_pass)
	{
		if (a_pass != currentPass) {
			currentPass = nullptr;
			currentInstance = nullptr;
			currentOrnament = nullptr;
			currentCardsOnly.reset();
			currentShape = nullptr;
			currentVariant = nullptr;
			currentDepthOnly = false;
			return;
		}
		if (currentInstance && (currentVariant || currentCardsOnly || currentInstance->asset->carried)) {
			D3D11_VIEWPORT viewport{};
			const bool haveViewport = cardsHidden && GetCardViewport(viewport);
			if (currentCardsOnly)
				DrawCards(*currentInstance, haveViewport ? &viewport : nullptr, false, nullptr, nullptr, currentCardsOnly);
			else if (currentOrnament)
				DrawCards(*currentInstance, haveViewport ? &viewport : nullptr, currentDepthOnly, currentShape, currentOrnament);
			else
				Draw(*currentInstance, currentVariant, haveViewport ? &viewport : nullptr, currentDepthOnly);
		}
		if (cardsHidden) {
			auto& shadowState = globals::game::shadowState->GetRuntimeData();
			shadowState.viewPort = savedViewport;
			shadowState.stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_VIEWPORT);
			cardsHidden = false;
		}
		currentPass = nullptr;
		currentInstance = nullptr;
		currentOrnament = nullptr;
		currentCardsOnly.reset();
		currentShape = nullptr;
		currentVariant = nullptr;
		currentDepthOnly = false;
	}
}
