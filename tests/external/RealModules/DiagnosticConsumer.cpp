#include <fstream>
#include <iterator>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::ifstream input(argv[1], std::ios::binary);
    if (!input) return 3;
    const std::string json{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    const auto has = [&](const char* field) {
        return json.find(field) != std::string::npos;
    };
    return has("\"schemaVersion\":1") &&
                   has("\"revision\":") &&
                   has("\"complete\":true") &&
                   has("\"evidenceComplete\":true") &&
                   has("\"systemHosts\":[") &&
                   has("\"plans\":[") &&
                   has("\"worlds\":{") &&
                   has("\"modules\":{") &&
                   has("\"resources\":{") &&
                   has("\"tickets\":[")
               ? 0
               : 4;
}
