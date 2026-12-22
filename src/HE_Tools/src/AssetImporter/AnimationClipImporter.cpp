#include "AnimationClipImporter.h"
#include <cstdint>
#include "ImporterCommon.h"
#include "Diagnostics/Logger.h"
#include "cgltf.h"

#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/matrix_decompose.hpp>

namespace
{

static void logError(const std::string& msg)
{
    HE_LOG_ERROR(Tool, "%s", ("AnimationClipImporter: " + msg).c_str());
}

// Build joint-node → skin index lookup (first skin only).
static std::unordered_map<const cgltf_node*, uint32_t>
buildJointMap(const cgltf_data& data)
{
    std::unordered_map<const cgltf_node*, uint32_t> m;
    if (data.skins_count == 0) return m;
    const cgltf_skin& skin = data.skins[0];
    for (cgltf_size i = 0; i < skin.joints_count; ++i)
        m[skin.joints[i]] = static_cast<uint32_t>(i);
    return m;
}

// Read all float values from an accessor into a std::vector<float>.
static std::vector<float> readFloats(const cgltf_accessor* acc)
{
    if (!acc) return {};
    const cgltf_size components =
        (acc->type == cgltf_type_vec4) ? 4 :
        (acc->type == cgltf_type_vec3) ? 3 :
        (acc->type == cgltf_type_vec2) ? 2 : 1;
    std::vector<float> out(acc->count * components);
    for (cgltf_size i = 0; i < acc->count; ++i)
        cgltf_accessor_read_float(acc, i, out.data() + i * components,
                                  static_cast<cgltf_size>(components));
    return out;
}

// The runtime interpolates every channel linearly (AnimationEval.cpp), so the two other
// glTF modes are rewritten into keys that give the same curve under a linear walk.
//
// STEP: each value holds until just before the next key. The holding key sits one float
// below it, so a sample taken exactly ON a key reads the new value, as glTF demands.
// Blender writes every motionless channel this way (two equal keys).
static void stepToLinear(AnimationChannel& ch, size_t comps)
{
    std::vector<float> times, values;
    for (size_t i = 0; i < ch.times.size(); ++i)
    {
        const auto cur = ch.values.begin() + static_cast<std::ptrdiff_t>(i * comps);
        if (i > 0 && !std::equal(cur, cur + static_cast<std::ptrdiff_t>(comps), cur - static_cast<std::ptrdiff_t>(comps)))
        {
            const float hold = std::nextafter(ch.times[i], ch.times[i - 1]);
            if (hold > ch.times[i - 1])
            {
                times.push_back(hold);
                values.insert(values.end(), cur - static_cast<std::ptrdiff_t>(comps), cur);
            }
        }
        times.push_back(ch.times[i]);
        values.insert(values.end(), cur, cur + static_cast<std::ptrdiff_t>(comps));
    }
    ch.times = std::move(times);
    ch.values = std::move(values);
}

// CUBICSPLINE: three elements per key (in-tangent, value, out-tangent), baked at 30 Hz
// with the keys themselves kept exact.
static void cubicToLinear(AnimationChannel& ch, size_t comps)
{
    constexpr float kStep = 1.0f / 30.0f;
    const auto element = [&](size_t key, size_t part, size_t c) { return ch.values[(key * 3 + part) * comps + c]; };
    std::vector<float> times, values;
    const auto push = [&](float t, std::array<float, 4> v)
    {
        if (comps == 4)
        {
            const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3]);
            if (len > 0.0f) for (float& x : v) x /= len;
        }
        times.push_back(t);
        values.insert(values.end(), v.begin(), v.begin() + static_cast<std::ptrdiff_t>(comps));
    };
    for (size_t i = 0; i < ch.times.size(); ++i)
    {
        std::array<float, 4> v{};
        for (size_t c = 0; c < comps; ++c) v[c] = element(i, 1, c);
        push(ch.times[i], v);
        if (i + 1 == ch.times.size()) break;
        const float span  = ch.times[i + 1] - ch.times[i];
        const int   steps = static_cast<int>(std::ceil(span / kStep));
        for (int s = 1; s < steps; ++s)
        {
            const float u = static_cast<float>(s) / static_cast<float>(steps), u2 = u * u, u3 = u2 * u;
            for (size_t c = 0; c < comps; ++c)
                v[c] = (2 * u3 - 3 * u2 + 1) * element(i, 1, c) + (u3 - 2 * u2 + u) * span * element(i, 2, c)
                     + (3 * u2 - 2 * u3) * element(i + 1, 1, c) + (u3 - u2) * span * element(i + 1, 0, c);
            push(ch.times[i] + u * span, v);
        }
    }
    ch.times = std::move(times);
    ch.values = std::move(values);
}

// A joint the animation leaves alone keeps its node's own transform (glTF 2.0, 3.11). The
// clip has to say so: the evaluator's default for a joint without a channel is the
// identity, which pulls the joint onto its parent and folds the character up.
static void addRestChannels(const cgltf_skin& skin, AnimationClipAsset& clip)
{
    std::vector<std::array<bool, 3>> has(skin.joints_count, { false, false, false });
    for (const AnimationChannel& ch : clip.channels)
        has[ch.jointIndex][static_cast<size_t>(ch.path)] = true;

    for (cgltf_size j = 0; j < skin.joints_count; ++j)
    {
        const cgltf_node& node = *skin.joints[j];
        glm::vec3 t(0.0f), s(1.0f);
        glm::quat r(1.0f, 0.0f, 0.0f, 0.0f);
        if (node.has_matrix)
        {
            glm::vec3 skew; glm::vec4 perspective;
            glm::decompose(glm::make_mat4(node.matrix), s, r, t, skew, perspective);
        }
        else
        {
            if (node.has_translation) t = glm::make_vec3(node.translation);
            if (node.has_rotation)    r = glm::quat(node.rotation[3], node.rotation[0], node.rotation[1], node.rotation[2]);
            if (node.has_scale)       s = glm::make_vec3(node.scale);
        }
        const auto add = [&](AnimPathType path, std::vector<float> value)
        {
            if (has[j][static_cast<size_t>(path)]) return;
            AnimationChannel ch;
            ch.jointIndex = static_cast<uint32_t>(j);
            ch.path       = path;
            ch.times      = { 0.0f };
            ch.values     = std::move(value);
            clip.channels.push_back(std::move(ch));
        };
        add(AnimPathType::Translation, { t.x, t.y, t.z });
        add(AnimPathType::Rotation,    { r.x, r.y, r.z, r.w });
        add(AnimPathType::Scale,       { s.x, s.y, s.z });
    }
}

// glTF animation names are free-form text and end up as a file name — keep only
// characters that are safe on every target file system, so an artist-named clip
// ("Run / Fast") cannot produce an unwritable path or escape the output folder.
static std::string sanitizeFileStem(const std::string& name)
{
    std::string out;
    out.reserve(name.size());
    for (unsigned char c : name)
        out.push_back((std::isalnum(c) || c == '_' || c == '-') ? static_cast<char>(c) : '_');
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? std::string("clip") : out;
}

// The clip's asset name: the glTF's own animation name, or a deterministic
// fallback for unnamed animations.
static std::string clipName(const cgltf_animation& anim, cgltf_size index,
                            const std::filesystem::path& sourcePath)
{
    return anim.name ? std::string(anim.name)
                     : (sourcePath.stem().string() + "_anim" + std::to_string(index));
}

// The file stem one clip is written under: sanitised, prefixed with the glTF's
// own stem, and made unique against the stems already handed out for this file.
// importAndWrite() and outputPaths() must agree exactly, so both come here.
static std::string clipFileStem(const std::string& name, const std::string& prefix,
                                std::unordered_set<std::string>& usedStems)
{
    // import() already prefixes unnamed clips with the source stem; only add
    // the prefix when the glTF supplied its own name, so two characters that
    // both export a "Run" animation do not fight over one file.
    std::string stem = sanitizeFileStem(name);
    if (stem.rfind(prefix, 0) != 0)
        stem = prefix + stem;

    // Two animations may legitimately carry the same name inside one glTF.
    std::string unique = stem;
    for (int n = 2; !usedStems.insert(unique).second; ++n)
        unique = stem + "_" + std::to_string(n);
    return unique;
}

} // namespace

std::vector<std::unique_ptr<AnimationClipAsset>>
AnimationClipImporter::import(const std::filesystem::path& sourcePath)
{
    cgltf_options options{};
    cgltf_data*   data = nullptr;

    cgltf_result res = cgltf_parse_file(&options, sourcePath.string().c_str(), &data);
    if (res != cgltf_result_success)
    {
        logError(sourcePath.string() + ": parse failed");
        return {};
    }
    res = cgltf_load_buffers(&options, data, sourcePath.string().c_str());
    if (res != cgltf_result_success)
    {
        logError(sourcePath.string() + ": buffer load failed");
        cgltf_free(data);
        return {};
    }

    const auto jointMap = buildJointMap(*data);

    std::vector<std::unique_ptr<AnimationClipAsset>> clips;
    clips.reserve(data->animations_count);

    for (cgltf_size ai = 0; ai < data->animations_count; ++ai)
    {
        const cgltf_animation& anim = data->animations[ai];
        auto clip = std::make_unique<AnimationClipAsset>();
        clip->type = HE::AssetType::AnimationClip;
        clip->name = clipName(anim, ai, sourcePath);

        float maxTime = 0.0f;

        for (cgltf_size ci = 0; ci < anim.channels_count; ++ci)
        {
            const cgltf_animation_channel& ch  = anim.channels[ci];
            const cgltf_animation_sampler& smp = *ch.sampler;

            // Require the target node to be a known joint in the first skin.
            if (!ch.target_node) continue;
            auto jit = jointMap.find(ch.target_node);
            if (jit == jointMap.end()) continue;

            AnimPathType path;
            switch (ch.target_path)
            {
            case cgltf_animation_path_type_translation: path = AnimPathType::Translation; break;
            case cgltf_animation_path_type_rotation:    path = AnimPathType::Rotation;    break;
            case cgltf_animation_path_type_scale:       path = AnimPathType::Scale;       break;
            default: continue; // weights etc. not supported
            }

            AnimationChannel channel;
            channel.jointIndex = jit->second;
            channel.path       = path;
            channel.times      = readFloats(smp.input);
            channel.values     = readFloats(smp.output);

            const size_t comps = (path == AnimPathType::Rotation) ? 4 : 3;
            const size_t perKey = (smp.interpolation == cgltf_interpolation_type_cubic_spline) ? 3 : 1;
            if (channel.times.empty() || channel.values.size() != channel.times.size() * comps * perKey)
            {
                HE_LOG_WARN(Tool, "%s", ("AnimationClipImporter: " + sourcePath.filename().string() + ": '"
                    + clip->name + "' has a channel whose key and value counts do not match, skipped").c_str());
                continue;
            }
            if (smp.interpolation == cgltf_interpolation_type_step)              stepToLinear(channel, comps);
            else if (smp.interpolation == cgltf_interpolation_type_cubic_spline) cubicToLinear(channel, comps);

            if (!channel.times.empty())
                maxTime = std::max(maxTime, channel.times.back());

            clip->channels.push_back(std::move(channel));
        }

        // Nothing but rest channels would turn a clip that animates no joint into a pose.
        if (!clip->channels.empty()) addRestChannels(data->skins[0], *clip);

        clip->duration = maxTime;
        clips.push_back(std::move(clip));
    }

    cgltf_free(data);
    return clips;
}

AnimationClipImporter::WriteResult AnimationClipImporter::importAndWrite(
    const std::filesystem::path& sourcePath,
    const std::filesystem::path& contentRoot,
    const std::filesystem::path& relativeOutputDir)
{
    WriteResult result;

    const std::string  gltfStem = sanitizeFileStem(sourcePath.stem().string());
    const std::string  prefix   = gltfStem + "_";
    std::unordered_set<std::string> usedStems;

    for (auto& clip : import(sourcePath))
    {
        if (!clip) continue;

        const std::string unique = clipFileStem(clip->name, prefix, usedStems);

        clip->path = Importer::toAssetPath(relativeOutputDir / (unique + ".hasset"));
        if (Importer::writeAsset(*clip, contentRoot))
        {
            ++result.written;
            HE_LOG_INFO(Tool, "%s",
                ("AnimationClipImporter: " + sourcePath.filename().string() + " -> "
                 + clip->path + " (" + std::to_string(clip->channels.size())
                 + " channels, " + std::to_string(clip->duration) + "s)").c_str());
        }
        else
        {
            ++result.failed;
            logError("failed to write " + clip->path);
        }
    }
    return result;
}

std::vector<std::string> AnimationClipImporter::outputPaths(
    const std::filesystem::path& sourcePath,
    const std::filesystem::path& relativeOutputDir)
{
    std::vector<std::string> paths;

    cgltf_options options{};
    cgltf_data*   data = nullptr;
    // JSON only — animations_count and the animation names are filled in without
    // touching the (potentially large) .bin buffers. A file that does not parse
    // answers "no outputs"; the import itself then reports the real error.
    if (cgltf_parse_file(&options, sourcePath.string().c_str(), &data) != cgltf_result_success)
        return paths;

    const std::string  gltfStem = sanitizeFileStem(sourcePath.stem().string());
    const std::string  prefix   = gltfStem + "_";
    std::unordered_set<std::string> usedStems;

    paths.reserve(data->animations_count);
    for (cgltf_size ai = 0; ai < data->animations_count; ++ai)
    {
        const std::string unique =
            clipFileStem(clipName(data->animations[ai], ai, sourcePath), prefix, usedStems);
        paths.push_back(Importer::toAssetPath(relativeOutputDir / (unique + ".hasset")));
    }

    cgltf_free(data);
    return paths;
}
