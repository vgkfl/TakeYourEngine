#include "../Runtime/SceneDocument/module.cpp"
#include "../../AssemblyAuthoring/Authoring/RegistrationWriter.hpp"
int main(int argc,char** argv){if(argc!=3)return 2;tye::scene_document::DocumentResources resources;
    const std::array registrations{resources.Content.Registration(),resources.Data.Registration()};return tye::package_author::Write(argv[1],argv[2],"tye.scene_document",registrations);}
