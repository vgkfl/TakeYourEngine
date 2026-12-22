#include "FakeFBX/include/Data/tye/fake_fbx/FakeFbxData.hpp"

int main() {
    tye::fake_data::Mesh mesh;
    mesh.Label = "plain-data";
    return mesh.Label.empty() ? 1 : 0;
}
