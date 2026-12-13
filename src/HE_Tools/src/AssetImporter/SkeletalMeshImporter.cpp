#include "SkeletalMeshImporter.h"
#include <algorithm>
#include <cstdint>
#include "ImporterCommon.h"
#include "MeshImporter.h"
#include "ClusterBuild.h"
#include "ContentManager/ClusterMesh.h"
#include "ContentManager/ContentManager.h"
#include "Diagnostics/Logger.h"

// cgltf may already be defined via MeshImporter.cpp in the same link unit —
// include the header only here (implementation defined exactly once elsewhere).
#include "cgltf.h"

#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <unordered_map>

namespace
{

void logError(const std::string& msg)
{
    HE_LOG_ERROR(Tool, "%s", ("SkeletalMeshImporter: " + msg).c_str());
}

// Build the joint-index lookup: cgltf_node* → index in skin.joints[]
static std::unordered_map<const cgltf_node*, int32_t>
buildJointMap(const cgltf_skin& skin)
{
    std::unordered_map<const cgltf_node*, int32_t> m;
    for (cgltf_size i = 0; i < skin.joints_count; ++i)
        m[skin.joints[i]] = static_cast<int32_t>(i);
    return m;
}

// Find the parent index of joint[i]: the joint whose cgltf_node contains
// joints[i] as a direct child.
static int32_t findParent(const cgltf_skin& skin, cgltf_size jointIdx,
                           const std::unordered_map<const cgltf_node*, int32_t>& map)
{
    const cgltf_node* target = skin.joints[jointIdx];
    for (cgltf_size j = 0; j < skin.joints_count; ++j)
    {
        if (j == jointIdx) continue;
        const cgltf_node* node = skin.joints[j];
        for (cgltf_size c = 0; c < node->children_count; ++c)
            if (node->children[c] == target) return static_cast<int32_t>(j);
    }
    return -1; // root
}

} // namespace

std::unique_ptr<SkeletalMeshAsset> SkeletalMeshImporter::import(
    const std::filesystem::path&   sourcePath,
    const std::filesystem::path&   contentRoot,
    const std::filesystem::path&   relativeOutputDir,
    const ImportSettings&          settings,
    const Importer::OutputTargets& outputs)
{
    cgltf_options options{};
    cgltf_data*   data = nullptr;

    cgltf_result res = cgltf_parse_file(&options, sourcePath.string().c_str(), &data);
    if (res != cgltf_result_success)
    {
        logError(sourcePath.string() + ": parse failed");
        return nullptr;
    }
    res = cgltf_load_buffers(&options, data, sourcePath.string().c_str());
    if (res != cgltf_result_success)
    {
        logError(sourcePath.string() + ": buffer load failed");
        cgltf_free(data);
        return nullptr;
    }

    auto mesh = std::make_unique<SkeletalMeshAsset>();
    mesh->type = HE::AssetType::SkeletalMesh;
    const std::string stem = sourcePath.stem().string();
    // The file this lands in: a re-import of an asset the user renamed has to hit
    // that file, not one freshly named after the source.
    const auto out = Importer::resolveOutput(outputs.asset, relativeOutputDir,
                                             stem + "_skeletal");
    // The name follows the file only where a re-import pinned one — otherwise
    // putting the source's stem back into the META of a renamed asset would leave
    // file and name disagreeing about what it is called. A FIRST import keeps the
    // historical name, the glTF's stem without the "_skeletal" the file name
    // carries: taking it from the file here would rename every already-imported
    // character in every picker that shows the asset's name rather than its file.
    mesh->name = outputs.asset.empty() ? stem : out.name;

    // ── Geometry ────────────────────────────────────────────────────────────────
    // Where each primitive's indices land, for the section table built after the
    // bake — the same bookkeeping MeshImporter keeps.
    std::vector<Importer::BakedPrimitive> baked;
    for (cgltf_size ni = 0; ni < data->nodes_count; ++ni)
    {
        const cgltf_node& node = data->nodes[ni];
        if (!node.mesh) continue;

        // Skinned nodes: the skin matrices handle world placement; baking the node
        // transform into vertices would corrupt the IBM-based skinning math.
        //
        // NEVER transpose here: cgltf_node_transform_world writes a COLUMN-major
        // float[16] (translation lands in mat[12..14], exactly as the glTF spec
        // stores node.matrix), and glm::make_mat4 is a raw memcpy into glm's
        // column-major mat4 — so it consumes that layout directly. An earlier
        // glm::transpose() here silently dropped the translation (the transposed
        // 4th column became (0,0,0,1)) and inverted the rotation of every
        // non-skinned node inside a skeleton file. MeshImporter.cpp gets this right.
        float mat[16];
        cgltf_node_transform_world(&node, mat);
        glm::mat4 world = (node.skin != nullptr)
            ? glm::mat4(1.0f)
            : glm::make_mat4(mat);

        Importer::MeshVertexStreams streams{ mesh->vertices, mesh->normals, mesh->uvs };

        for (cgltf_size pi = 0; pi < node.mesh->primitives_count; ++pi)
        {
            // Positions/normals/UVs (including the glTF→engine V flip) are the
            // static importer's code path; only the skin streams are extra here.
            // The UV set follows the primitive's own material — see MeshImporter.
            const cgltf_primitive& prim = node.mesh->primitives[pi];
            const int wantedUv = Importer::gltfMaterialUvSet(prim.material);
            const auto indexStart = static_cast<uint32_t>(mesh->indices.size());
            const auto attrs = Importer::appendPrimitive(
                prim, world, settings.uniformScale,
                streams, mesh->indices, wantedUv);
            if (!attrs.position) continue;
            baked.push_back({ indexStart,
                              static_cast<uint32_t>(mesh->indices.size()) - indexStart,
                              prim.material });
            if (attrs.uvSet != wantedUv)
                HE_LOG_WARN(Tool, "%s",
                    ("SkeletalMeshImporter: " + sourcePath.filename().string()
                     + ": a material samples TEXCOORD_" + std::to_string(wantedUv)
                     + " but the mesh has no such UV set — fell back to TEXCOORD_"
                     + std::to_string(attrs.uvSet) + ", its textures will be misplaced").c_str());

            Importer::appendSkinning(attrs, mesh->boneIDs, mesh->boneWeights);
        }
    }

    if (mesh->vertices.empty())
    {
        logError(sourcePath.string() + ": no geometry found");
        cgltf_free(data);
        return nullptr;
    }

    // ── Skeleton ────────────────────────────────────────────────────────────────
    if (data->skins_count > 0)
    {
        const cgltf_skin& skin   = data->skins[0];
        auto              jmap   = buildJointMap(skin);

        mesh->skeleton.resize(skin.joints_count);
        for (cgltf_size ji = 0; ji < skin.joints_count; ++ji)
        {
            SkeletonJoint& out = mesh->skeleton[ji];
            out.name   = skin.joints[ji]->name ? skin.joints[ji]->name : ("joint_" + std::to_string(ji));
            out.parent = findParent(skin, ji, jmap);

            // Read inverse bind matrix (column-major float[16])
            if (skin.inverse_bind_matrices && ji < skin.inverse_bind_matrices->count)
            {
                cgltf_accessor_read_float(skin.inverse_bind_matrices, ji,
                                          out.inverseBindMatrix.data(), 16);
            }
            else
            {
                // Identity
                std::fill(out.inverseBindMatrix.begin(), out.inverseBindMatrix.end(), 0.0f);
                out.inverseBindMatrix[0] = out.inverseBindMatrix[5] =
                out.inverseBindMatrix[10] = out.inverseBindMatrix[15] = 1.0f;
            }
        }
    }

    // ── Material ────────────────────────────────────────────────────────────────
    // `materialPath` lands in chunk MREF, which every renderer resolves as a
    // MATERIAL reference (ContentManager::resolveMaterialRef). This used to store
    // the base-color TEXTURE path directly, so the lookup always came back empty
    // and skinned meshes rendered untextured; import the same materials+textures
    // the static MeshImporter writes instead.
    //
    // The stem passed here is only a fallback for UNNAMED materials and embedded
    // images, and it stays derived from the SOURCE, never from the mesh's own
    // (possibly renamed) name — so ordinary imports keep writing exactly the file
    // names they always have.
    Importer::GltfMaterialImport materials;
    if (settings.importMaterials)
        materials = Importer::importGltfMaterials(
            data, sourcePath, contentRoot, relativeOutputDir, stem, outputs);
    mesh->materialPath = materials.primary;
    // Nothing resolved — importMaterials is off, or the glTF declares no materials.
    // MREF is written unconditionally from this freshly built
    // asset, so an empty field here BLANKS the material reference of every scene that
    // uses the character; meshSidecarAssets would then return nothing, leaving no way
    // for a later re-import to find the sidecar again. outputs.material is that same
    // reference, read off the mesh by reimport() before it ran.
    if (mesh->materialPath.empty())
        mesh->materialPath = outputs.material;

    // Sections, exactly as the static importer builds them (one per material,
    // indices regrouped; the skin streams are per VERTEX and untouched). The
    // skinned DRAW path does not read the table yet — it still draws the whole
    // mesh with `materialPath` — but the asset carries it from here on.
    mesh->sections = Importer::buildMeshSections(
        data, baked, Importer::gltfPrimaryMaterial(data), materials.paths, mesh->indices);
    if (!mesh->sections.empty() && mesh->sections[0].materialPath.empty())
        mesh->sections[0].materialPath = mesh->materialPath;

    cgltf_free(data);

    // ── Write asset ─────────────────────────────────────────────────────────────
    mesh->path = out.path;
    // The cluster DAG, as MeshImporter builds it for a static mesh (gpu-driven step 14 draws its cut skinned).
    mesh->clusters.clear();   // a re-import's old DAG belongs to the old geometry
    {
        StaticMeshAsset slots;
        slots.materialPath = mesh->materialPath;
        slots.sections     = mesh->sections;
        ContentManager materials(contentRoot.string());   // the sidecars this import just wrote
        if (mesh->indices.size() / 3 > 128 && MeshImporter::drawsOnlyOpaque(slots, materials))
            mesh->clusters = HE::encodeClusterMesh(ClusterBuild::build(*mesh));
    }
    if (!Importer::writeAsset(*mesh, contentRoot, sourcePath))
        return nullptr;

    return mesh;
}
