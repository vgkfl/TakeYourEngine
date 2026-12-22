#include "ufbx.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

namespace fs = std::filesystem;
using Scene = std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)>;
constexpr double kLegacyImportScale = 0.01;
constexpr size_t kLegacyRootBoneIndex = 2;

std::string str(ufbx_string value) { return {value.data, value.length}; }

std::string quote(const std::string &value) {
    std::ostringstream out;
    out << '"';
    for (unsigned char ch : value) {
        switch (ch) {
        case '"': out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
            if (ch < 0x20) {
                out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                    << static_cast<unsigned>(ch) << std::dec << std::setfill(' ');
            } else {
                out << ch;
            }
        }
    }
    return out.str() + '"';
}

void vec3(std::ostream &out, ufbx_vec3 v, double scale = 1.0) {
    out << '[' << v.x * scale << ',' << v.y * scale << ',' << v.z * scale << ']';
}

ufbx_vec3 subtract(ufbx_vec3 a, ufbx_vec3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

const char *axis(ufbx_coordinate_axis value) {
    switch (value) {
    case UFBX_COORDINATE_AXIS_POSITIVE_X: return "+X";
    case UFBX_COORDINATE_AXIS_NEGATIVE_X: return "-X";
    case UFBX_COORDINATE_AXIS_POSITIVE_Y: return "+Y";
    case UFBX_COORDINATE_AXIS_NEGATIVE_Y: return "-Y";
    case UFBX_COORDINATE_AXIS_POSITIVE_Z: return "+Z";
    case UFBX_COORDINATE_AXIS_NEGATIVE_Z: return "-Z";
    default: return "unknown";
    }
}

Scene load(const fs::path &path) {
    ufbx_load_opts options{};
    options.generate_missing_normals = true;
    options.clean_skin_weights = true;
    options.load_external_files = false;
    ufbx_error error{};
    Scene scene(ufbx_load_file(path.string().c_str(), &options, &error), &ufbx_free_scene);
    if (!scene) {
        char message[1024];
        ufbx_format_error(message, sizeof(message), &error);
        throw std::runtime_error(path.string() + ": " + message);
    }
    return scene;
}

struct Inputs {
    fs::path model, idle, walk, run, out;
    double sampleRate = 30.0;
};

bool within(const fs::path &path, const fs::path &directory) {
    const fs::path resolved = fs::weakly_canonical(path);
    const fs::path root = fs::weakly_canonical(directory);
    auto part = resolved.begin();
    for (auto expected = root.begin(); expected != root.end(); ++expected, ++part) {
        if (part == resolved.end() || *part != *expected) return false;
    }
    return true;
}

Inputs parse(int argc, char **argv) {
    Inputs inputs;
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 >= argc) throw std::runtime_error("option requires a value: " + std::string(argv[i]));
        const std::string option = argv[i];
        const std::string value = argv[i + 1];
        if (option == "--model") inputs.model = value;
        else if (option == "--idle") inputs.idle = value;
        else if (option == "--walk") inputs.walk = value;
        else if (option == "--run") inputs.run = value;
        else if (option == "--out") inputs.out = value;
        else if (option == "--sample-rate") inputs.sampleRate = std::stod(value);
        else throw std::runtime_error("unknown option: " + option);
    }
    if (inputs.model.empty() || inputs.idle.empty() || inputs.walk.empty() ||
        inputs.run.empty() || inputs.out.empty()) {
        throw std::runtime_error("required: --model FBX --idle FBX --walk FBX --run FBX --out EXISTING_DIR");
    }
    if (!std::isfinite(inputs.sampleRate) || inputs.sampleRate < 1.0 || inputs.sampleRate > 240.0) {
        throw std::runtime_error("--sample-rate must be between 1 and 240 Hz");
    }
    for (const fs::path &path : {inputs.model, inputs.idle, inputs.walk, inputs.run}) {
        if (!fs::is_regular_file(path)) throw std::runtime_error("missing input FBX: " + path.string());
    }
    if (!fs::is_directory(inputs.out)) throw std::runtime_error("--out must be an existing directory");
    if (!within(inputs.out, fs::temp_directory_path()) && !within(inputs.out, "/tmp")) {
        throw std::runtime_error("--out must be within a system temporary directory");
    }
    if (fs::exists(inputs.out / "report.json")) throw std::runtime_error("report.json already exists; refusing overwrite");
    return inputs;
}

std::vector<const ufbx_node *> skeletonNodes(const ufbx_scene &scene) {
    std::unordered_set<const ufbx_node *> used;
    for (size_t i = 0; i < scene.nodes.count; ++i) {
        const ufbx_node *meshNode = scene.nodes[i];
        if (!meshNode || !meshNode->mesh) continue;
        for (size_t d = 0; d < meshNode->mesh->skin_deformers.count; ++d) {
            const ufbx_skin_deformer *skin = meshNode->mesh->skin_deformers[d];
            for (size_t c = 0; c < skin->clusters.count; ++c) {
                for (const ufbx_node *node = skin->clusters[c]->bone_node; node; node = node->parent) {
                    used.insert(node);
                }
            }
        }
    }
    std::vector<const ufbx_node *> nodes;
    for (size_t i = 0; i < scene.nodes.count; ++i) {
        if (used.count(scene.nodes[i])) nodes.push_back(scene.nodes[i]);
    }
    return nodes;
}

void writeModel(std::ostream &out, const ufbx_scene &scene, const fs::path &path,
                const std::vector<const ufbx_node *> &bones) {
    out << "\"model\":{\"source\":" << quote(path.string())
        << ",\"unitMeters\":" << scene.settings.unit_meters
        << ",\"fps\":" << scene.settings.frames_per_second
        << ",\"axes\":{\"right\":" << quote(axis(scene.settings.axes.right))
        << ",\"up\":" << quote(axis(scene.settings.axes.up))
        << ",\"front\":" << quote(axis(scene.settings.axes.front)) << "},\"meshes\":[";
    bool first = true;
    for (size_t i = 0; i < scene.nodes.count; ++i) {
        const ufbx_node *node = scene.nodes[i];
        if (!node || !node->mesh) continue;
        if (!first) out << ',';
        first = false;
        const ufbx_mesh *mesh = node->mesh;
        out << "{\"node\":" << quote(str(node->name)) << ",\"name\":" << quote(str(mesh->name))
            << ",\"vertices\":" << mesh->num_vertices << ",\"indices\":" << mesh->num_indices
            << ",\"faces\":" << mesh->num_faces << ",\"triangles\":" << mesh->num_triangles
            << ",\"skinDeformers\":" << mesh->skin_deformers.count << ",\"materials\":[";
        for (size_t m = 0; m < node->materials.count; ++m) {
            if (m) out << ',';
            out << quote(str(node->materials[m]->name));
        }
        out << "]}";
    }
    out << "],\"bones\":[";
    std::unordered_map<const ufbx_node *, size_t> index;
    for (size_t i = 0; i < bones.size(); ++i) index[bones[i]] = i;
    for (size_t i = 0; i < bones.size(); ++i) {
        const ufbx_node *node = bones[i];
        if (i) out << ',';
        out << "{\"index\":" << i << ",\"name\":" << quote(str(node->name))
            << ",\"parentIndex\":";
        auto parent = index.find(node->parent);
        if (parent == index.end()) out << "null";
        else out << parent->second;
        out << ",\"bindTranslationRaw\":";
        vec3(out, node->local_transform.translation);
        out << '}';
    }
    out << "],\"textureReferences\":[";
    for (size_t i = 0; i < scene.texture_files.count; ++i) {
        if (i) out << ',';
        const ufbx_texture_file &file = scene.texture_files[i];
        out << "{\"relative\":" << quote(str(file.relative_filename))
            << ",\"absolute\":" << quote(str(file.absolute_filename)) << '}';
    }
    out << "]}";
}

void writeClip(std::ostream &out, const char *label, const fs::path &path,
               const std::string &rootName, double sampleRate) {
    Scene scene = load(path);
    if (!scene->anim_stacks.count) throw std::runtime_error("no animation stack: " + path.string());
    const ufbx_anim_stack *stack = scene->anim_stacks[0];
    const ufbx_node *root = ufbx_find_node(scene.get(), rootName.c_str());
    if (!root) throw std::runtime_error("root bone '" + rootName + "' absent from " + path.string());
    const double begin = stack->time_begin, end = stack->time_end;
    const double duration = end - begin;
    if (!std::isfinite(duration) || duration <= 0.0 || duration * sampleRate > 10000.0) {
        throw std::runtime_error("invalid or excessive animation duration: " + path.string());
    }
    const size_t intervals = static_cast<size_t>(std::ceil(duration * sampleRate));
    const ufbx_vec3 start = ufbx_evaluate_transform(stack->anim, root, begin).translation;
    const ufbx_vec3 finish = ufbx_evaluate_transform(stack->anim, root, end).translation;
    out << quote(label) << ":{\"source\":" << quote(path.string())
        << ",\"stack\":" << quote(str(stack->name))
        << ",\"unitMeters\":" << scene->settings.unit_meters
        << ",\"axes\":{\"right\":" << quote(axis(scene->settings.axes.right))
        << ",\"up\":" << quote(axis(scene->settings.axes.up))
        << ",\"front\":" << quote(axis(scene->settings.axes.front)) << "}"
        << ",\"beginSeconds\":" << begin << ",\"endSeconds\":" << end
        << ",\"durationSeconds\":" << duration << ",\"rootNode\":" << quote(rootName)
        << ",\"cycleDeltaRaw\":";
    vec3(out, subtract(finish, start));
    out << ",\"cycleDeltaImportScaled\":";
    vec3(out, subtract(finish, start), kLegacyImportScale);
    out << ",\"wrapJumpRaw\":";
    vec3(out, subtract(start, finish));
    out << ",\"samples\":[";
    ufbx_vec3 previous = start;
    for (size_t i = 0; i <= intervals; ++i) {
        if (i) out << ',';
        const double time = i == intervals ? end : std::min(end, begin + i / sampleRate);
        const ufbx_vec3 current = ufbx_evaluate_transform(stack->anim, root, time).translation;
        const ufbx_vec3 delta = i ? subtract(current, previous) : ufbx_vec3{};
        out << "{\"timeSeconds\":" << time << ",\"translationRaw\":";
        vec3(out, current);
        out << ",\"deltaRaw\":";
        vec3(out, delta);
        out << ",\"deltaImportScaled\":";
        vec3(out, delta, kLegacyImportScale);
        out << '}';
        previous = current;
    }
    out << "]}";
}

} // namespace

int main(int argc, char **argv) {
    try {
        const Inputs inputs = parse(argc, argv);
        Scene model = load(inputs.model);
        const auto bones = skeletonNodes(*model);
        if (bones.size() <= kLegacyRootBoneIndex) {
            throw std::runtime_error("model does not contain legacy root-motion bone index 2");
        }
        const std::string rootName = str(bones[kLegacyRootBoneIndex]->name);
        std::ostringstream report;
        report << std::setprecision(10);
        report << "{\"schema\":\"tye.stage2.asset-probe.v1\",\"legacyImportScale\":"
               << kLegacyImportScale << ",\"rootBoneIndex\":" << kLegacyRootBoneIndex
               << ",\"rootBoneName\":" << quote(rootName) << ',';
        writeModel(report, *model, inputs.model, bones);
        report << ",\"clips\":{\"sampleRateHz\":" << inputs.sampleRate << ',';
        writeClip(report, "Idle", inputs.idle, rootName, inputs.sampleRate);
        report << ',';
        writeClip(report, "Walk", inputs.walk, rootName, inputs.sampleRate);
        report << ',';
        writeClip(report, "Run", inputs.run, rootName, inputs.sampleRate);
        report << "}}\n";
        const fs::path reportPath = inputs.out / "report.json";
        std::ofstream file(reportPath, std::ios::binary);
        if (!file) throw std::runtime_error("cannot open output: " + reportPath.string());
        file << report.str();
        if (!file) throw std::runtime_error("cannot write output: " + reportPath.string());
        std::cout << reportPath << '\n';
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "asset_probe: " << error.what() << '\n';
        return 1;
    }
}
