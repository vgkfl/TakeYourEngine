#include "../Runtime/FbxViews/module.cpp"
#include "../../AssemblyAuthoring/Authoring/RegistrationWriter.hpp"
int main(int argc,char** argv){if(argc!=3)return 2;ModuleState state;return tye::package_author::Write(argv[1],argv[2],"tye.fbx.views",state.Registrations());}
