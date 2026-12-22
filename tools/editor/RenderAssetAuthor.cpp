#include <Render/include/Support/tye/render/AssetCodec.hpp>
#include <ResourceManager/include/Support/tye/resource/ResourceImporterAuthor.hpp>
#include <filesystem>
#include <cstdio>
#include <fstream>
#include <iostream>

// Seed author assets once. Existing project files are never overwritten;
// subsequent edits belong to the project resource authoring workflow.
template<class T>
void Save(const std::filesystem::path& path,const T& data) {
    if(std::filesystem::exists(path))throw std::runtime_error("asset already exists: "+path.string());
    tye::resource_author::EncodedWriter writer;tye::ResourceModuleError error{};
    if(!tye::render::AssetCodec<T>{}.Serialize(&data,writer,&error))throw std::runtime_error("asset encode failed");
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path,std::ios::binary);
    file.write(reinterpret_cast<const char*>(writer.Bytes.data()),writer.Bytes.size());
    file.close();
    if(!file){std::error_code ignored;std::filesystem::remove(path,ignored);throw std::runtime_error("asset write failed");}
}
int main(int argc,char** argv) {
    if(argc!=2){std::cerr<<"Usage: tye_render_asset_author ASSET_ROOT (new defaults only)\n";return 2;}
    try {
        const auto root=std::filesystem::path(argv[1]);
        const auto shader=root/"Shaders/Standard.shader",material=root/"Materials/DefaultCube.material";
        if(std::filesystem::exists(shader)||std::filesystem::exists(material))throw std::runtime_error("default assets already exist; no files changed");
        tye::render::MaterialData cube{};
        cube.Shader.High=0x188f87f6a5b64d92ull;cube.Shader.Low=0x839dd893586d5e71ull;std::strcpy(cube.Shader.Subresource,"Shader");
        cube.Parameters.BaseColorFactor[0]=.72f;cube.Parameters.BaseColorFactor[1]=.74f;cube.Parameters.BaseColorFactor[2]=.78f;
        cube.Parameters.Roughness=.65f;cube.DoubleSided=1;
        Save(shader,tye::render::ShaderData{});
        try{Save(material,cube);}catch(...){std::error_code ignored;std::filesystem::remove(shader,ignored);throw;}
        std::cout<<"Created Shader + Material author assets; existing assets were not changed.\n";return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
